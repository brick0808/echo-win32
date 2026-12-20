#include "core/echo_core.h"
#include "platform/platform.h"
#include "ui/ui.h"
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <objbase.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <deque>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

using namespace echo;
using namespace std::chrono_literals;

static const wchar_t* HOST_CLASS = L"EchoHostWindow";
static const wchar_t* APP_TITLE = L"Echo";
static const UINT WM_APP_TRAY = WM_APP + 1;
static const UINT WM_APP_UI = WM_APP + 2;
static const UINT WM_APP_QUIT = WM_APP + 3;
static const UINT WM_APP_TOAST = WM_APP + 4;

static long long steady_ms_now() { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

enum MenuId { ID_STATUS = 100, ID_START, ID_START_EN, ID_STOP, ID_CANCEL, ID_RELOAD_CONFIG, ID_DEFAULT_EN, ID_MUTE, ID_AUTOSTART, ID_OPEN_CONFIG, ID_OPEN_VOCAB, ID_OPEN_DATA, ID_MIC_SETTINGS, ID_VERSION, ID_QUIT, ID_RECENT_BASE = 1000 };

struct Command { enum Type { Start, StartEn, Stop, Cancel, Shutdown, RetryPolish, TempTranslate } type; int arg = 0; std::string sid; };
struct Toast { std::string text; bool error = false; std::wstring icon; };

static std::atomic<bool> g_toast_pending{false};

struct AsrSession {
    WinHttpWebSocket ws;
    AsrConfig cfg; std::string corpus; std::map<std::string, std::string> headers;
    std::mutex mu; std::condition_variable cv;
    std::deque<std::vector<uint8_t>> queue; size_t queued_bytes = 0; size_t dropped_bytes = 0;
    bool finishing = false; bool closed = false; bool failed = false; bool ready = false; bool finished = false; bool reconnecting = false; bool disconnected = false; uint64_t epoch = 0;
    std::string error; TranscriptAccumulator acc; std::thread sender, receiver; int reconnect_count = 0;
    bool connect_and_update(std::string* err) {
        if (!ws.connect(cfg.endpoint, headers, err)) return false;
        std::string upd = build_asr_session_update(cfg, corpus); if (!ws.send_text(upd, err)) return false;
        return true;
    }
    bool start(const AsrConfig& c, const std::string& corp, const std::map<std::string, std::string>& env, std::string* err) {
        cfg = c; corpus = corp;
        std::string key = resolved_api_key(cfg.api_key, cfg.api_key_env, env); if (key.empty()) { if (err) *err = "未配置百炼 ASR Key"; return false; }
        try { parse_url(cfg.endpoint, true); } catch (const std::exception& e) { if (err) *err = e.what(); return false; }
        headers["Authorization"] = "Bearer " + key; headers["OpenAI-Beta"] = "realtime=v1";
        if (!connect_and_update(err)) return false;
        sender = std::thread([this]() { sender_loop(); }); receiver = std::thread([this]() { receiver_loop(); }); return true;
    }
    void push_audio(const uint8_t* pcm, size_t len) { std::lock_guard<std::mutex> lk(mu); queue.emplace_back(pcm, pcm + len); queued_bytes += len; while (queued_bytes > ASR_MAX_OUTBOUND_BYTES && !queue.empty()) { queued_bytes -= queue.front().size(); dropped_bytes += queue.front().size(); queue.pop_front(); } cv.notify_all(); }
    bool try_reconnect() {
        { std::lock_guard<std::mutex> lk(mu); reconnecting = true; ready = false; } cv.notify_all();
        ws.close();
        for (int attempt = 1; attempt <= 3; ++attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min(300 * attempt, 3000)));
            std::string err; if (connect_and_update(&err)) { { std::lock_guard<std::mutex> lk(mu); reconnecting = false; ready = true; ++reconnect_count; ++epoch; } cv.notify_all(); return true; }
        }
        { std::lock_guard<std::mutex> lk(mu); reconnecting = false; } cv.notify_all(); return false;
    }
    void sender_loop() {
        auto ready_deadline = std::chrono::steady_clock::now() + 500ms; { std::unique_lock<std::mutex> lk(mu); cv.wait_until(lk, ready_deadline, [this]() { return ready || closed || failed; }); }
        for (;;) {
            std::vector<uint8_t> chunk; bool do_finish = false; bool need_reconnect = false;
            { std::unique_lock<std::mutex> lk(mu); cv.wait_for(lk, 50ms, [this]() { return !queue.empty() || (finishing && queue.empty()) || closed || failed || disconnected; });
              if (closed || failed) return; if (disconnected && !finishing) need_reconnect = true; else if (!queue.empty()) { chunk = std::move(queue.front()); queue.pop_front(); queued_bytes -= chunk.size(); } else if (finishing && queue.empty()) do_finish = true; }
            if (need_reconnect) { if (!try_reconnect()) { { std::lock_guard<std::mutex> lk(mu); failed = true; } cv.notify_all(); return; } { std::lock_guard<std::mutex> lk(mu); disconnected = false; } continue; }
            if (!chunk.empty()) { std::string err; std::string payload = build_asr_audio_append(chunk.data(), chunk.size()); if (!ws.send_text(payload, &err)) { bool can_retry = false; { std::lock_guard<std::mutex> lk(mu); can_retry = !finishing && !closed; } if (can_retry && try_reconnect()) { std::string e2; if (ws.send_text(payload, &e2)) continue; } { std::lock_guard<std::mutex> lk(mu); failed = true; error = err; } cv.notify_all(); return; } continue; }
            if (do_finish) { std::string err; std::vector<uint8_t> zeros(ASR_TAIL_SILENCE_BYTES, 0); for (size_t off = 0; off < zeros.size(); off += ASR_CHUNK_BYTES) { size_t n = std::min(ASR_CHUNK_BYTES, zeros.size() - off); if (!ws.send_text(build_asr_audio_append(zeros.data() + off, n), &err)) { std::lock_guard<std::mutex> lk(mu); failed = true; error = err; } cv.notify_all(); if (failed) return; } if (!ws.send_text(build_asr_session_finish(), &err)) { std::lock_guard<std::mutex> lk(mu); failed = true; error = err; cv.notify_all(); } return; }
        }
    }
    void receiver_loop() {
        for (;;) {
            uint64_t my_epoch = 0; { std::lock_guard<std::mutex> lk(mu); my_epoch = epoch; }
            std::string msg, err; int r = ws.recv_text(&msg, &err);
            if (r <= 0) {
                bool again = false;
                { std::unique_lock<std::mutex> lk(mu);
                  if (closed || finished) break;
                  if (epoch != my_epoch) { again = true; }
                  else if (finishing) { failed = true; error = r == 0 ? "连接已关闭" : err; cv.notify_all(); break; }
                  else { disconnected = true; error = r == 0 ? "连接已关闭" : err; cv.notify_all();
                         cv.wait_for(lk, std::chrono::milliseconds(12000), [&]() { return epoch != my_epoch || closed || finished || failed; });
                         if (epoch != my_epoch && !closed && !finished && !failed) again = true; else { if (!failed && !closed && !finished) failed = true; } }
                }
                if (again) continue; break;
            }
            if (msg.find("\"session.updated\"") != std::string::npos) { std::lock_guard<std::mutex> lk(mu); ready = true; cv.notify_all(); }
            if (msg.find("\"session.finished\"") != std::string::npos) { std::lock_guard<std::mutex> lk(mu); finished = true; cv.notify_all(); break; }
            acc.apply_event_json(msg);
        }
        { std::lock_guard<std::mutex> lk(mu); closed = true; cv.notify_all(); }
    }
    void finish(std::string* text, bool* warning) {
        { std::lock_guard<std::mutex> lk(mu); finishing = true; cv.notify_all(); }
        auto deadline = std::chrono::steady_clock::now() + 6000ms; { std::unique_lock<std::mutex> lk(mu); cv.wait_until(lk, deadline, [this]() { return finished || failed || closed; }); }
        ws.close(); if (sender.joinable()) sender.join(); if (receiver.joinable()) receiver.join();
        std::lock_guard<std::mutex> lk(mu); acc.flush_partial_as_segment(); if (text) *text = acc.final_text(); bool warn = acc.protocol_warning || failed || !finished || dropped_bytes > 0; if (warning) *warning = warn;
    }
    void cancel() { { std::lock_guard<std::mutex> lk(mu); closed = true; finishing = true; cv.notify_all(); } ws.close(); if (sender.joinable()) sender.join(); if (receiver.joinable()) receiver.join(); }
};

struct SynthSource {
    std::thread t; std::atomic<bool> stop{false}; std::function<void(const int16_t*, size_t)> cb; double phase = 0;
    void start(std::function<void(const int16_t*, size_t)> c) { cb = std::move(c); t = std::thread([this]() { const int n = 320; while (!stop.load()) { std::vector<int16_t> pcm(n); for (int i = 0; i < n; ++i) { phase += 2.0 * 3.141592653589793 * 440.0 / 16000.0; pcm[i] = (int16_t)(std::sin(phase) * 2200.0); } if (cb) cb(pcm.data(), pcm.size()); std::this_thread::sleep_for(20ms); } }); }
    void halt() { stop = true; if (t.joinable()) t.join(); }
};

struct WavWriter {
    std::fstream f; uint32_t data_bytes = 0; bool is_open = false;
    bool open(const std::filesystem::path& p) { std::error_code ec; std::filesystem::create_directories(p.parent_path(), ec); f.open(p, std::ios::in | std::ios::out | std::ios::binary | std::ios::trunc); if (!f) return false; uint8_t h[44]; write_wav_header(h, 0); f.write((const char*)h, 44); is_open = true; return true; }
    void write(const uint8_t* d, size_t n) { if (!is_open) return; f.write((const char*)d, (std::streamsize)n); data_bytes += (uint32_t)n; if ((data_bytes % 64000) < n) f.flush(); }
    void finalize() { if (!is_open) return; uint8_t h[44]; write_wav_header(h, data_bytes); f.seekp(0); f.write((const char*)h, 44); f.flush(); f.close(); is_open = false; }
    void discard() { if (!is_open) return; f.close(); is_open = false; }
};

struct App {
    HINSTANCE instance = nullptr; HWND host = nullptr; CapsuleWindow capsule; ForegroundWatcher watcher; Logger logger;
    DataPaths paths; Config cfg; bool config_valid = true; std::string config_error; bool first_run = false; Vocab vocab; std::unique_ptr<HistoryStore> history;
    HANDLE single_mutex = nullptr; HICON icon_normal = nullptr, icon_alert = nullptr; NOTIFYICONDATAW nid{}; bool tray_added = false; UINT taskbar_created = 0;
    std::thread controller; std::mutex mu; std::condition_variable cv; std::deque<Command> queue; bool shutdown_requested = false;
    std::atomic<bool> cancel_flag{false}; std::atomic<int> state{0}; std::atomic<double> elapsed_ms{0}; WaveformMeter meter; WaveformTrace wave_trace; std::atomic<long long> toast_until_ms{0};
    std::mutex audio_mu; std::deque<std::vector<int16_t>> audio_q;
    AudioCapture audio; SynthSource synth; bool synthetic = false; bool copy_only = false;
    std::mutex ui_mu; CapsuleModel ui_model; bool ui_visible = false;
    std::mutex status_mu; std::string status_text; std::string error_text; bool default_en = false; std::string last_error;
    std::atomic<bool> quit_after{false};
    bool session_app_changed = false;
    Config active_cfg;

    void set_status(const std::string& s) { std::lock_guard<std::mutex> lk(status_mu); status_text = s; }
    void set_error(const std::string& s) { std::lock_guard<std::mutex> lk(status_mu); error_text = s; last_error = s; }
    void post_ui() { if (host) PostMessageW(host, WM_APP_UI, 0, 0); }
    void show_ui(const CapsuleModel& m) { { std::lock_guard<std::mutex> lk(ui_mu); ui_model = m; ui_visible = true; } post_ui(); }
    void hide_ui() { if (steady_ms_now() < toast_until_ms.load()) return; { std::lock_guard<std::mutex> lk(ui_mu); ui_visible = false; } post_ui(); }
    void enqueue(Command c) { { std::lock_guard<std::mutex> lk(mu); queue.push_back(c); } cv.notify_one(); }
    void on_pcm(const int16_t* pcm, size_t samples) { std::vector<int16_t> v(pcm, pcm + samples); { std::lock_guard<std::mutex> lk(audio_mu); audio_q.push_back(std::move(v)); } }

    void register_hotkeys(); void unregister_hotkeys();
    bool apply_hotkeys_transaction(const Config& candidate, std::string* err);
    void reload_config_and_hotkeys();
    void run_retry(const std::string& sid, bool translate);
    void tray_add(); void tray_remove(); void update_tray_tip();
    void show_menu(); void handle_menu(int id);
    void run_ui();
    void run_controller();
    bool start_session(OutputMode mode, std::string* err);
    void record_loop(AsrSession& asr, WavWriter& wav, const std::filesystem::path& wav_path, double* duration_secs, bool* cancelled, bool* shutdown);
    void finish_session(AsrSession& asr, WavWriter& wav, const std::filesystem::path& wav_path, OutputMode mode, TargetInfo target, double duration_secs, bool cancelled, bool asr_warn, std::string asr_text);
    void deliver_output(const std::string& text, const TargetInfo& target);
    void copy_text(const std::string& text);
    void show_toast(const std::string& text, bool error = false);
    std::vector<HistoryEntry> recent_entries(int n);
};

static App* g_app = nullptr;

// ------------------------- hotkeys -------------------------
static bool parse_hotkey_spec(const HotkeySpec& h, UINT* mods, UINT* vk) {
    UINT m = 0; for (auto& raw : h.modifiers) { std::string s = to_lower(trim(raw)); if (s == "ctrl" || s == "control") m |= MOD_CONTROL; else if (s == "alt" || s == "option") m |= MOD_ALT; else if (s == "shift") m |= MOD_SHIFT; else if (s == "win" || s == "super" || s == "command" || s == "cmd") m |= MOD_WIN; else return false; }
    if (m == 0) return false; std::string k = to_lower(trim(h.key)); UINT v = 0;
    if (k.size() == 1 && k[0] >= 'a' && k[0] <= 'z') v = (UINT)(k[0] - 'a' + 'A'); else if (k == "space") v = VK_SPACE; else if (k == "enter" || k == "return") v = VK_RETURN; else if (k == "tab") v = VK_TAB; else return false;
    *mods = m; *vk = v; return true;
}
void App::register_hotkeys() {
    unregister_hotkeys(); UINT mods = 0, vk = 0; if (parse_hotkey_spec(cfg.hotkey, &mods, &vk)) { if (!RegisterHotKey(host, 1, mods | MOD_NOREPEAT, vk)) logger.event("hotkey.register_failed", {{"slot", "primary"}}); }
    if (cfg.translate_hotkey && parse_hotkey_spec(*cfg.translate_hotkey, &mods, &vk)) { if (!RegisterHotKey(host, 2, mods | MOD_NOREPEAT, vk)) logger.event("hotkey.register_failed", {{"slot", "translate"}}); }
}
void App::unregister_hotkeys() { if (host) { for (int i = 1; i <= 3; ++i) UnregisterHotKey(host, i); } }
bool App::apply_hotkeys_transaction(const Config& candidate, std::string* err) {
    UINT pm = 0, pv = 0; if (!parse_hotkey_spec(candidate.hotkey, &pm, &pv)) { if (err) *err = "主热键配置无效"; return false; }
    bool hasT = candidate.translate_hotkey.has_value(); UINT tm = 0, tv = 0; if (hasT && !parse_hotkey_spec(*candidate.translate_hotkey, &tm, &tv)) { if (err) *err = "翻译热键配置无效"; return false; }
    auto rollback = [&]() {
        for (int i = 1; i <= 3; ++i) UnregisterHotKey(host, i);
        UINT m0 = 0, v0 = 0; if (parse_hotkey_spec(cfg.hotkey, &m0, &v0)) RegisterHotKey(host, 1, m0 | MOD_NOREPEAT, v0);
        if (cfg.translate_hotkey && parse_hotkey_spec(*cfg.translate_hotkey, &m0, &v0)) RegisterHotKey(host, 2, m0 | MOD_NOREPEAT, v0);
    };
    UnregisterHotKey(host, 1); UnregisterHotKey(host, 2);
    if (!RegisterHotKey(host, 1, pm | MOD_NOREPEAT, pv)) { rollback(); if (err) *err = "主热键注册失败，可能被其他软件占用"; return false; }
    if (hasT && !RegisterHotKey(host, 2, tm | MOD_NOREPEAT, tv)) { rollback(); if (err) *err = "翻译热键注册失败，可能被其他软件占用"; return false; }
    return true;
}
void App::reload_config_and_hotkeys() {
    if (state.load() != 0) { show_toast("请先结束当前会话再重新加载配置", true); return; }
    ConfigLoad cl = load_config_file(paths.config_file);
    if (!cl.error.empty()) { config_valid = false; config_error = cl.error; set_error("配置错误: " + cl.error); show_toast("配置错误，未应用: " + cl.error, true); update_tray_tip(); return; }
    std::string herr; if (!apply_hotkeys_transaction(cl.config, &herr)) { show_toast(herr, true); return; }
    cfg = cl.config; config_valid = true; config_error.clear(); { std::lock_guard<std::mutex> lk(status_mu); error_text.clear(); } set_status("空闲"); update_tray_tip(); logger.event("config.reloaded"); show_toast("配置与热键已重新加载");
}

// ------------------------- tray -------------------------
void App::tray_add() {
    if (!icon_normal) icon_normal = make_tray_icon(false); if (!icon_alert) icon_alert = make_tray_icon(true);
    ZeroMemory(&nid, sizeof(nid)); nid.cbSize = sizeof(nid); nid.hWnd = host; nid.uID = 1; nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP; nid.uCallbackMessage = WM_APP_TRAY; nid.hIcon = icon_normal; wcscpy_s(nid.szTip, L"Echo for Windows");
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) { logger.event("tray.add_failed"); return; } nid.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &nid); tray_added = true; update_tray_tip();
}
void App::tray_remove() { if (tray_added) { Shell_NotifyIconW(NIM_DELETE, &nid); tray_added = false; } }
void App::update_tray_tip() {
    if (!tray_added) return; std::string s; { std::lock_guard<std::mutex> lk(status_mu); s = error_text.empty() ? status_text : error_text; } if (s.empty()) s = "Echo for Windows"; std::wstring w = wide_from_utf8(s); wcsncpy_s(nid.szTip, w.c_str(), _TRUNCATE); nid.uFlags = NIF_TIP | NIF_SHOWTIP; Shell_NotifyIconW(NIM_MODIFY, &nid);
}

std::vector<HistoryEntry> App::recent_entries(int n) { try { auto v = history->load(); if ((int)v.size() > n) v.resize(n); return v; } catch (...) { return {}; } }

void App::show_menu() {
    HMENU m = CreatePopupMenu(); int st = state.load(); std::string status, err; bool den = false; { std::lock_guard<std::mutex> lk(status_mu); status = status_text; err = error_text; den = default_en; }
    std::string top = status.empty() ? "Echo 空闲" : status; if (!err.empty()) top = "Echo — " + err; AppendMenuW(m, MF_STRING | MF_GRAYED, ID_STATUS, wide_from_utf8(top).c_str()); AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    if (st == 0) { AppendMenuW(m, MF_STRING, ID_START, L"开始听写（中文整理）"); AppendMenuW(m, MF_STRING, ID_START_EN, L"开始英文直译"); } else if (st == 2) { AppendMenuW(m, MF_STRING, ID_STOP, L"结束并整理/翻译"); AppendMenuW(m, MF_STRING, ID_CANCEL, L"取消本次录音"); } else { AppendMenuW(m, MF_STRING | MF_GRAYED, ID_STOP, L"处理中…"); AppendMenuW(m, MF_STRING, ID_CANCEL, L"取消当前处理"); }
    AppendMenuW(m, MF_STRING | (den ? MF_CHECKED : 0), ID_DEFAULT_EN, L"默认输出为英文（仅本次运行）");
    HMENU recent = CreatePopupMenu(); auto entries = recent_entries(20); if (entries.empty()) AppendMenuW(recent, MF_STRING | MF_GRAYED, ID_STATUS, L"暂无历史记录"); for (size_t i = 0; i < entries.size(); ++i) { auto& e = entries[i];
        std::string badge = e.status == "completed" ? "[完成] " : (e.status == "polish_failed" ? "[未润色] " : (e.status == "asr_failed" ? "[失败] " : "[待处理] "));
        std::string label = badge + e.created_at.substr(11, 5) + "  " + (e.polished_text.empty() ? e.raw_text : e.polished_text); label = truncate_graphemes(replace_all(replace_all(label, "\r", " "), "\n", " "), 36);
        HMENU item = CreatePopupMenu(); int base = ID_RECENT_BASE + (int)i * 10; bool idle = st == 0; std::string emode = e.output_mode; bool unknown_mode = !emode.empty() && emode != "polish" && emode != "translate_to_english";
        AppendMenuW(item, MF_STRING, base + 0, L"复制偏好文本"); AppendMenuW(item, MF_STRING, base + 1, L"复制原文");
        AppendMenuW(item, MF_STRING | ((idle && !unknown_mode) ? 0 : MF_GRAYED), base + 2, L"重新润色");
        AppendMenuW(item, MF_STRING | ((idle && !unknown_mode && emode != "translate_to_english") ? 0 : MF_GRAYED), base + 3, L"临时翻译为英文");
        if (!e.audio_path.empty()) AppendMenuW(item, MF_STRING, base + 4, L"定位 WAV 文件");
        AppendMenuW(recent, MF_POPUP, (UINT_PTR)item, wide_from_utf8(label).c_str()); } AppendMenuW(m, MF_POPUP, (UINT_PTR)recent, L"最近记录");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr); AppendMenuW(m, MF_STRING | (cfg.mute_background_audio ? MF_CHECKED : 0), ID_MUTE, L"录音时静音外放"); AppendMenuW(m, MF_STRING | (autostart_enabled() ? MF_CHECKED : 0), ID_AUTOSTART, L"开机自动启动"); AppendMenuW(m, MF_STRING, ID_OPEN_CONFIG, L"打开配置"); AppendMenuW(m, MF_STRING, ID_RELOAD_CONFIG, L"重新加载配置与热键"); AppendMenuW(m, MF_STRING, ID_OPEN_VOCAB, L"打开词表"); AppendMenuW(m, MF_STRING, ID_OPEN_DATA, L"打开数据目录"); AppendMenuW(m, MF_STRING, ID_MIC_SETTINGS, L"麦克风隐私设置"); AppendMenuW(m, MF_SEPARATOR, 0, nullptr); AppendMenuW(m, MF_STRING | MF_GRAYED, ID_VERSION, L"Echo for Windows 1.2.1（原生 Win32）"); AppendMenuW(m, MF_STRING, ID_QUIT, L"退出 Echo");
    SetForegroundWindow(host); POINT pt{}; GetCursorPos(&pt); int id = (int)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, host, nullptr); PostMessageW(host, WM_NULL, 0, 0); DestroyMenu(m); if (id) handle_menu(id);
}
void App::handle_menu(int id) {
    if (id >= ID_RECENT_BASE) { auto entries = recent_entries(20); int rel = id - ID_RECENT_BASE; size_t idx = (size_t)(rel / 10); int act = rel % 10; if (idx >= entries.size()) return; auto& e = entries[idx];
        if (act == 0) { OutputMode pm = OutputMode::Polish; if (auto p = parse_output_mode(e.output_mode)) pm = *p; copy_text(history_preferred_text(e, pm)); show_toast("已复制到剪贴板"); return; }
        if (act == 1) { copy_text(e.raw_text); show_toast("已复制原文"); return; }
        if (act == 2) { Command c{}; c.type = Command::RetryPolish; c.sid = e.id; enqueue(c); return; }
        if (act == 3) { Command c{}; c.type = Command::TempTranslate; c.sid = e.id; enqueue(c); return; }
        if (act == 4 && !e.audio_path.empty()) { std::filesystem::path wp = paths.root / wide_from_utf8(e.audio_path); std::wstring cmd = L"explorer.exe /select,\"" + wp.wstring() + L"\""; _wsystem(cmd.c_str()); return; }
        return; }
    switch (id) {
        case ID_RELOAD_CONFIG: reload_config_and_hotkeys(); break;
        case ID_START: enqueue({Command::Start, 0}); break; case ID_START_EN: enqueue({Command::StartEn, 0}); break; case ID_STOP: enqueue({Command::Stop, 0}); break; case ID_CANCEL: cancel_flag = true; enqueue({Command::Cancel, 0}); break;
        case ID_DEFAULT_EN: { std::lock_guard<std::mutex> lk(status_mu); default_en = !default_en; } break;
        case ID_MUTE: { if (state.load() != 0) { show_toast("请先结束当前会话再切换静音设置", true); break; } cfg.mute_background_audio = !cfg.mute_background_audio; } break;
        case ID_AUTOSTART: { std::string err; if (!set_autostart(!autostart_enabled(), &err)) show_toast(err, true); } break;
        case ID_OPEN_CONFIG: open_text_file(paths.config_file); break; case ID_OPEN_VOCAB: open_text_file(paths.vocab_file); break; case ID_OPEN_DATA: open_folder(paths.root); break; case ID_MIC_SETTINGS: open_mic_privacy_settings(); break;
        case ID_QUIT: enqueue({Command::Shutdown, 0}); PostMessageW(host, WM_APP_QUIT, 0, 0); break;
    }
}

void App::copy_text(const std::string& text) { std::string err; uint32_t seq = 0; write_clipboard_text(text, false, &seq, &err); if (!err.empty()) logger.error(err); }
void App::show_toast(const std::string& text, bool error) { CapsuleModel m; m.error = error; m.message = text; m.recording = false; m.polishing = false; m.wide = true; toast_until_ms = steady_ms_now() + 2600; { std::lock_guard<std::mutex> lk(ui_mu); ui_model = m; ui_visible = true; } post_ui(); std::thread([this]() { std::this_thread::sleep_for(2600ms); if (state.load() == 0 && steady_ms_now() >= toast_until_ms.load()) { { std::lock_guard<std::mutex> lk(ui_mu); ui_visible = false; } post_ui(); } }).detach(); }

// ------------------------- UI thread -------------------------
void App::run_ui() {
    MSG msg; while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
}

static LRESULT CALLBACK host_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App* app = g_app; if (!app) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == app->taskbar_created) { app->tray_added = false; app->tray_add(); return 0; }
    switch (msg) {
        case WM_APP_TRAY: { UINT ev = LOWORD(lp); if (ev == WM_CONTEXTMENU || ev == WM_RBUTTONUP || ev == WM_LBUTTONUP) app->show_menu(); return 0; }
        case WM_APP_UI: { CapsuleModel m; bool vis = false; { std::lock_guard<std::mutex> lk(app->ui_mu); m = app->ui_model; vis = app->ui_visible; } if (vis) { if (!app->capsule.visible()) app->capsule.show(m); else app->capsule.update(m); } else app->capsule.hide(); return 0; }
        case WM_HOTKEY: { int id = (int)wp; if (id == 1) { int st = app->state.load(); if (st == 0) { bool den = false; { std::lock_guard<std::mutex> lk(app->status_mu); den = app->default_en; } app->enqueue({den ? Command::StartEn : Command::Start, 0}); } else if (st == 2) app->enqueue({Command::Stop, 0}); } else if (id == 2) { int st = app->state.load(); if (st == 0) app->enqueue({Command::StartEn, 0}); else if (st == 2) app->enqueue({Command::Stop, 0}); } else if (id == 3) { app->cancel_flag = true; app->enqueue({Command::Cancel, 0}); } return 0; }
        case WM_APP_QUIT: DestroyWindow(hwnd); return 0;
        case WM_CLOSE: app->enqueue({Command::Shutdown, 0}); DestroyWindow(hwnd); return 0;
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION: if (wp) { app->enqueue({Command::Shutdown, 0}); } return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ------------------------- output -------------------------
void App::deliver_output(const std::string& text, const TargetInfo& target) {
    if (text.empty()) return; std::string err;
    auto copy_only_fallback = [&](const std::string& reason) { copy_text(text); show_toast(reason); };
    if (copy_only) { copy_only_fallback("已复制，请按 Ctrl+V"); return; }
    TargetInfo cur = capture_foreground_target();
    if (!same_target(target, cur)) { copy_only_fallback("前台应用已变化，已复制"); return; }
    if (target_is_elevated(target)) { copy_only_fallback("目标以管理员身份运行，请按 Ctrl+V"); return; }
    bool do_restore = cfg.clipboard_restore_mode != "off";
    ClipSnapshot snap;
    struct SnapGuard { ClipSnapshot* s; ~SnapGuard() { secure_clear_clipboard_snapshot(*s); } } guard{&snap};
    if (do_restore) {
        snap = snapshot_clipboard();
        if (!snap.complete && cfg.clipboard_restore_mode == "strict") { copy_only_fallback("原剪贴板未能完整备份，已复制待粘贴"); return; }
    }
    uint32_t seq = 0; if (!write_clipboard_text(text, true, &seq, &err)) { copy_only_fallback("写入剪贴板失败，请手动复制"); return; }
    if (!wait_modifiers_released(500)) { write_clipboard_text(text, false, &seq, &err); show_toast("已复制，请按 Ctrl+V"); return; }
    TargetInfo cur2 = capture_foreground_target();
    if (!same_target(target, cur2)) { write_clipboard_text(text, false, &seq, &err); show_toast("前台应用已变化，已复制"); return; }
    if (target_is_elevated(target)) { write_clipboard_text(text, false, &seq, &err); show_toast("目标以管理员身份运行，请按 Ctrl+V"); return; }
    if (!send_ctrl_v(&err)) { write_clipboard_text(text, false, &seq, &err); show_toast("已复制，请按 Ctrl+V"); return; }
    logger.event("output.paste_sent");
    if (do_restore) {
        int delay = std::max(80, cfg.paste_restore_delay_ms);
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        if (clipboard_sequence_is(seq)) { std::string e; restore_clipboard(snap, &e); }
    }
    show_toast("已发送粘贴");
}

// ------------------------- session pipeline -------------------------
static int64_t parse_iso8601_utc(const std::string& s) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%dZ", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    struct tm t{}; t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = h; t.tm_min = mi; t.tm_sec = se;
    time_t tt = _mkgmtime(&t); return (int64_t)tt;
}
static std::optional<std::string> build_recent_history(const DataPaths& paths, const std::string& app_name, int64_t now_ms) {
    if (app_name.empty()) return std::nullopt; std::vector<HistoryEntry> entries; try { HistoryStore hs(paths); entries = hs.load(); } catch (...) { return std::nullopt; }
    int64_t now_s = now_ms / 1000; std::vector<std::string> parts; size_t total = 0;
    for (auto& e : entries) {
        if (e.status != "completed") continue; if (!e.output_mode.empty() && e.output_mode != "polish") continue; if (e.disable_recent_history.value_or(false)) continue;
        if (!e.asr_warning.empty() || !e.audio_warning.empty() || !e.error_message.empty()) continue; if (!iequals(e.app_name, app_name)) continue;
        int64_t t = parse_iso8601_utc(e.created_at); if (t <= 0 || now_s - t > 180 || now_s - t < -5) continue;
        std::string text = trim(e.polished_text); if (text.empty() || grapheme_count(text) > 120) continue;
        if (total + grapheme_count(text) > 200) continue; parts.push_back(text); total += grapheme_count(text); if (parts.size() >= 2) break;
    }
    if (parts.empty()) return std::nullopt; return join(parts, "\n");
}
struct LlmCallOutcome { bool ok = false; std::string text; std::string error; int64_t elapsed_ms = 0; };
static LlmCallOutcome llm_call(const Config& cfg, const Vocab& vocab, OutputMode mode, const std::string& raw,
    const std::optional<std::string>& app_ctx, const std::optional<std::string>& preceding_context,
    const std::optional<std::string>& recent_history, const std::string& leading_seam, const std::string& trailing_seam,
    const std::map<std::string, std::string>& env, std::atomic<bool>& cancel) {
    LlmCallOutcome out; auto t0 = std::chrono::steady_clock::now();
    try {
        std::string sys = system_prompt(vocab, mode);
        std::string user = user_prompt(raw, app_ctx, preceding_context, recent_history, leading_seam, trailing_seam, mode);
        std::string body = build_llm_request_body(cfg.llm, sys, user);
        std::string base = validate_llm_base_url(cfg.llm.base_url); std::string url = base + "/chat/completions";
        std::string key = resolved_api_key(cfg.llm.api_key, cfg.llm.api_key_env, env); if (key.empty()) throw EchoError("llm", "未配置 LLM Key");
        std::map<std::string, std::string> headers; headers["Content-Type"] = "application/json"; headers["Accept"] = "text/event-stream"; headers["Authorization"] = "Bearer " + key;
        std::string sess = new_uuid(); for (auto& kv : cfg.llm.headers) { std::string v = replace_all(replace_all(kv.second, "{sessionId}", sess), "{version}", "1.2.1"); headers[kv.first] = v; }
        SseLineBuffer lb; SseAccumulator acc; std::string raw_body; std::string err;
        int status = http_post_stream(url, headers, body, (int)(cfg.llm.timeout_seconds * 1000.0), &cancel, [&](const char* data, size_t n) { raw_body.append(data, n); auto lines = lb.append(data, n); for (auto& line : lines) { if (!acc.feed_line(line)) return false; } return !cancel.load(); }, &err);
        if (status < 0) throw EchoError("llm", err.empty() ? "LLM 请求失败" : err); if (status != 200) throw EchoError("llm", "LLM 接口返回 HTTP " + std::to_string(status));
        if (auto last = lb.finish()) { acc.feed_line(*last); }
        if (acc.content.empty() && !acc.done) { std::string c = extract_non_sse_content(raw_body); acc.content = c; acc.done = true; }
        if (!acc.finish()) throw EchoError("llm", acc.error.empty() ? "模型未返回有效文本" : acc.error);
        out.text = trim(acc.content); out.ok = true; out.elapsed_ms = (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    } catch (const std::exception& ex) { out.ok = false; out.error = sanitize_diagnostic(ex.what()); out.elapsed_ms = (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); }
    return out;
}

bool App::start_session(OutputMode mode, std::string* err) {
    if (!config_valid) { if (err) *err = "配置无效: " + config_error; return false; }
    auto env = get_process_env(); std::string asr_key = resolved_api_key(cfg.asr.api_key, cfg.asr.api_key_env, env); if (asr_key.empty()) { if (err) *err = "未配置百炼 ASR Key，请检查 config.json 或环境变量"; return false; }
    if (mode == OutputMode::TranslateToEnglish) { if (!cfg.llm.enabled) { if (err) *err = "翻译需要启用 LLM"; return false; } if (resolved_api_key(cfg.llm.api_key, cfg.llm.api_key_env, env).empty()) { if (err) *err = "翻译需要配置 LLM Key"; return false; } }
    std::string vs = read_file_text(paths.vocab_file); vocab = parse_vocab(vs);
    TargetInfo start_target = capture_foreground_target(); if (!start_target.valid) start_target = watcher.last_external();
    toast_until_ms = 0; state = 1; cancel_flag = false; elapsed_ms = 0; meter.reset(); wave_trace.reset(); { std::lock_guard<std::mutex> lk(audio_mu); audio_q.clear(); }
    std::string sid = new_uuid(); std::filesystem::path wav_path = paths.pending_dir / (sid + ".wav");
    auto* asr = new AsrSession(); if (!asr->start(cfg.asr, vocab_corpus(vocab), env, err)) { delete asr; state = 0; return false; }
    WavWriter wav; if (!wav.open(wav_path)) { asr->cancel(); delete asr; if (err) *err = "无法创建录音文件"; state = 0; return false; }
    if (cfg.mute_background_audio) { std::string me; if (!mute_default_endpoint(paths.mute_journal, &me)) logger.event("mute.failed", {{"msg", me}}); }
    if (cfg.interaction_sounds) play_feedback_sound(0);
    state = 2; TargetInfo target = capture_foreground_target(); if (!target.valid) target = watcher.last_external();
    session_app_changed = start_target.valid && target.valid && !iequals(start_target.app_name, target.app_name);
    CapsuleModel cm; cm.recording = true; cm.translate = mode == OutputMode::TranslateToEnglish; cm.show_cancel = true; cm.muted = cfg.mute_background_audio; cm.elapsed_ms = 0; cm.message = ""; { std::lock_guard<std::mutex> lk(ui_mu); ui_model = cm; ui_visible = true; } post_ui();
    set_status(mode == OutputMode::TranslateToEnglish ? "录音中（英文直译）" : "录音中"); update_tray_tip();
    if (!RegisterHotKey(host, 3, MOD_NOREPEAT, VK_ESCAPE)) logger.event("hotkey.esc_unavailable"); if (synthetic) synth.start([this](const int16_t* p, size_t n) { on_pcm(p, n); }); else { std::string ae = audio.start([this](const int16_t* p, size_t n) { on_pcm(p, n); }); if (!ae.empty()) { asr->cancel(); delete asr; wav.discard(); std::error_code ec; std::filesystem::remove(wav_path, ec); if (cfg.mute_background_audio) { std::string me; restore_endpoint_mute(paths.mute_journal, &me); } state = 0; if (err) *err = ae; return false; } } logger.event("session.start", {{"mode", output_mode_str(mode)}}); bool cancelled = false, shutdown = false; double duration = 0;
    record_loop(*asr, wav, wav_path, &duration, &cancelled, &shutdown);
    if (cancelled || shutdown) { if (synthetic) synth.halt(); else audio.stop(); asr->cancel(); wav.discard(); std::error_code ec; std::filesystem::remove(wav_path, ec); if (cfg.mute_background_audio) { std::string me; restore_endpoint_mute(paths.mute_journal, &me); } if (cfg.interaction_sounds) play_feedback_sound(2); delete asr; state = 0; hide_ui(); set_status("空闲"); update_tray_tip(); return true; }
    finish_session(*asr, wav, wav_path, mode, target, duration, false, false, ""); delete asr; return true;
}

void App::record_loop(AsrSession& asr, WavWriter& wav, const std::filesystem::path& wav_path, double* duration_secs, bool* cancelled, bool* shutdown) {
    (void)wav_path; auto start = std::chrono::steady_clock::now(); bool speech = false; std::vector<uint8_t> asr_buf; auto last_ui = std::chrono::steady_clock::now(); std::string hint;
    for (;;) {
        Command cmd{}; bool has_cmd = false; { std::unique_lock<std::mutex> lk(mu); if (!queue.empty()) { cmd = queue.front(); queue.pop_front(); has_cmd = true; } else cv.wait_for(lk, 20ms); }
        if (has_cmd) { if (cmd.type == Command::Stop) break; if (cmd.type == Command::Cancel) { *cancelled = true; break; } if (cmd.type == Command::Shutdown) { *shutdown = true; *cancelled = true; break; } if (cmd.type == Command::Start || cmd.type == Command::StartEn) continue; }
        std::deque<std::vector<int16_t>> chunks; { std::lock_guard<std::mutex> lk(audio_mu); chunks.swap(audio_q); }
        for (auto& v : chunks) { wav.write((const uint8_t*)v.data(), v.size() * 2); meter.push_samples(v.data(), v.size()); if (meter.smoothed() > 0.003f) speech = true; const uint8_t* p = (const uint8_t*)v.data(); size_t bytes = v.size() * 2; asr_buf.insert(asr_buf.end(), p, p + bytes); while (asr_buf.size() >= ASR_CHUNK_BYTES) { asr.push_audio(asr_buf.data(), ASR_CHUNK_BYTES); asr_buf.erase(asr_buf.begin(), asr_buf.begin() + ASR_CHUNK_BYTES); } }
        auto now = std::chrono::steady_clock::now(); double ms = std::chrono::duration<double, std::milli>(now - start).count(); elapsed_ms = ms;
        if (!speech && ms > 4500 && hint.empty()) hint = "没有检测到语音，请检查麦克风";
        if (now - last_ui >= 33ms) { last_ui = now; CapsuleModel cm; cm.recording = true; cm.translate = state.load() == 2 && false; cm.show_cancel = true; cm.muted = cfg.mute_background_audio; wave_trace.push(meter.current()[WaveformMeter::kBarCount / 2]); cm.wave = wave_trace.points; cm.elapsed_ms = ms; cm.message = hint; { std::lock_guard<std::mutex> lk(ui_mu); bool tr = ui_model.translate; cm.translate = tr; ui_model = cm; ui_visible = true; } post_ui(); }
    }
    *duration_secs = elapsed_ms.load() / 1000.0;
    if (!asr_buf.empty()) asr.push_audio(asr_buf.data(), asr_buf.size());
    if (synthetic) synth.halt(); else audio.stop(); wav.finalize();
}

void App::finish_session(AsrSession& asr, WavWriter& wav, const std::filesystem::path& wav_path, OutputMode mode, TargetInfo target, double duration_secs, bool cancelled, bool asr_warn, std::string asr_text) {
    (void)cancelled; state = 3; { CapsuleModel cm; cm.polishing = true; cm.translate = mode == OutputMode::TranslateToEnglish; cm.show_cancel = true; cm.elapsed_ms = elapsed_ms.load(); { std::lock_guard<std::mutex> lk(ui_mu); cm.translate = (mode == OutputMode::TranslateToEnglish); ui_model = cm; ui_visible = true; } post_ui(); } set_status("正在整理…"); update_tray_tip();
    bool warn = asr_warn; std::string text; asr.finish(&text, &warn); if (!warn && text.empty()) { /* clean empty handled below */ }
    if (cfg.mute_background_audio) { std::string me; restore_endpoint_mute(paths.mute_journal, &me); }
    if (cfg.interaction_sounds) play_feedback_sound(1);
    if (text.empty() && !warn) { std::error_code ec; std::filesystem::remove(wav_path, ec); show_toast("未检测到语音内容"); state = 0; set_status("空闲"); update_tray_tip(); return; }
    std::string sid = utf8_from_wide(wav_path.stem().wstring()); std::string audio_rel = "recordings/pending/" + sid + ".wav";
    HistoryEntry e; e.id = sid; e.created_at = now_utc_iso8601(); e.duration_seconds = duration_secs; e.active_app = target.valid ? target.app_name : ""; e.raw_text = text; e.audio_path = audio_rel; e.status = "raw_saved"; e.output_mode = output_mode_str(mode); e.app_name = target.app_name; e.window_title = session_app_changed ? "" : target.window_title; if (session_app_changed) e.disable_recent_history = true; if (warn) e.asr_warning = "转写可能不完整";
    if (text.empty()) { e.status = "asr_failed"; e.error_message = warn ? "转写不完整且无可用文本" : "识别失败"; try { history->upsert(e); } catch (...) {} show_toast("识别失败，录音已保留", true); state = 0; set_status("空闲"); update_tray_tip(); return; }
    try { history->upsert(e); } catch (const std::exception& ex) { show_toast(std::string("历史写入失败: ") + ex.what(), true); state = 0; set_status("空闲"); update_tray_tip(); return; }
    std::string final_text = text; bool polish_failed = false; bool cancel_during_polish = false; auto env = get_process_env(); bool llm_ready = cfg.llm.enabled && !resolved_api_key(cfg.llm.api_key, cfg.llm.api_key_env, env).empty();
    bool need_llm = mode == OutputMode::TranslateToEnglish || (llm_ready && (int)grapheme_count(trim(text)) >= cfg.llm.min_chars_to_polish);
    auto t0 = std::chrono::steady_clock::now();
    if (need_llm && !llm_ready && mode == OutputMode::TranslateToEnglish) { polish_failed = true; final_text.clear(); }
    else if (need_llm) {
        std::optional<std::string> app_ctx; if (cfg.llm.send_active_window_context) { auto a = format_active_app_context(e.app_name.empty() ? std::nullopt : std::optional<std::string>(e.app_name), e.window_title.empty() ? std::nullopt : std::optional<std::string>(e.window_title)); if (!a.empty()) app_ctx = a; }
        int threshold = std::max(1, cfg.llm.chunk_polish_threshold_chars); int target = std::max(1, cfg.llm.chunk_target_chars);
        std::vector<TranscriptChunk> chunks; if ((int)grapheme_count(trim(text)) >= threshold && target < threshold) chunks = split_transcript(text, threshold, target);
        std::optional<std::string> recent_hist; if (mode == OutputMode::Polish && !session_app_changed && chunks.size() <= 1 && grapheme_count(trim(text)) <= 120) recent_hist = build_recent_history(paths, e.app_name, now_unix_ms());
        if (chunks.size() <= 1) {
            auto r = llm_call(cfg, vocab, mode, text, app_ctx, std::nullopt, recent_hist, "", "", env, cancel_flag);
            if (cancel_flag.load()) { polish_failed = true; cancel_during_polish = true; final_text.clear(); e.error_message = "已取消"; }
            else if (r.ok) { final_text = r.text; e.polish_latency_ms = r.elapsed_ms; }
            else { polish_failed = true; logger.event("llm.failed", {{"msg", r.error}}); if (mode == OutputMode::TranslateToEnglish) final_text.clear(); else if (cfg.fallback_to_raw_on_polish_error) { final_text = text; e.asr_warning = "润色失败，已回退 ASR 原文"; } else final_text.clear(); }
        } else {
            int n = (int)chunks.size(); std::vector<std::string> outputs(n); std::vector<std::string> errors(n); std::atomic<int> next{0}; std::atomic<bool> any_fail{false};
            int workers = std::max(1, std::min(std::min(cfg.llm.max_concurrent_chunks, n), 8)); std::vector<std::thread> ts;
            for (int w = 0; w < workers; ++w) ts.emplace_back([&]() {
                for (;;) { int i = next.fetch_add(1); if (i >= n || any_fail.load()) break;
                    std::optional<std::string> pctx; if (!chunks[i].preceding_context.empty()) pctx = chunks[i].preceding_context;
                    std::optional<std::string> ac; if (i == 0) ac = app_ctx;
                    auto r = llm_call(cfg, vocab, mode, chunks[i].text, ac, pctx, std::nullopt, chunks[i].leading_seam, chunks[i].trailing_seam, env, cancel_flag);
                    if (!r.ok || trim(r.text).empty()) { errors[i] = r.ok ? "模型未返回有效文本" : r.error; any_fail = true; } else outputs[i] = r.text; }
            });
            for (auto& t : ts) t.join();
            if (cancel_flag.load()) { polish_failed = true; cancel_during_polish = true; final_text.clear(); e.error_message = "已取消"; }
            else if (any_fail.load()) { std::string em; for (auto& x : errors) if (!x.empty()) { em = x; break; } polish_failed = true; logger.event("llm.failed", {{"msg", em}}); if (mode == OutputMode::TranslateToEnglish) final_text.clear(); else if (cfg.fallback_to_raw_on_polish_error) { final_text = text; e.asr_warning = "润色失败，已回退 ASR 原文"; } else final_text.clear(); }
            else { final_text = join_chunk_outputs(chunks, outputs, mode); e.polish_latency_ms = (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); }
        }
    }
    e.polished_text = final_text; if (!final_text.empty() && !polish_failed) e.status = "completed"; else if (polish_failed) { e.status = "polish_failed"; if (e.error_message.empty()) e.error_message = "整理/翻译失败"; }
    if (warn || polish_failed) e.status = (e.status == "completed" ? "polish_failed" : e.status);
    bool promoted = false;
    if (e.status == "completed" && !final_text.empty() && e.asr_warning.empty() && e.audio_warning.empty() && e.error_message.empty()) {
        std::filesystem::path dst = paths.recordings_dir / (sid + ".wav"); std::error_code ec;
        try { write_promotion_marker(paths, sid); std::filesystem::rename(wav_path, dst, ec); if (!ec) { e.audio_path = "recordings/" + sid + ".wav"; promoted = true; } else { clear_promotion_marker(paths); } } catch (...) { clear_promotion_marker(paths); }
    }
    try { history->upsert(e); } catch (const std::exception& ex) { logger.error(ex.what()); }
    if (promoted) clear_promotion_marker(paths);
    try { cleanup_recordings(paths, cfg.keep_audio_recordings); } catch (...) {}
    if (final_text.empty()) { show_toast(cancel_during_polish ? "已取消" : (mode == OutputMode::TranslateToEnglish ? "英文直译失败，已保留原文，可在最近记录重试" : "整理失败，已保留原文"), !cancel_during_polish); }
    else { deliver_output(final_text, target); }
    state = 0; set_status("空闲"); update_tray_tip(); if (final_text.empty()) { std::this_thread::sleep_for(1200ms); } hide_ui();
}

void App::run_retry(const std::string& sid, bool translate) {
    if (state.load() != 0) return;
    HistoryEntry e; bool found = false; try { for (auto& x : history->load()) { if (x.id == sid) { e = x; found = true; break; } } } catch (...) {}
    if (!found) { show_toast("未找到该条历史记录", true); return; }
    if (trim(e.raw_text).empty()) { show_toast("该记录没有可用的原文", true); return; }
    auto env = get_process_env(); if (!cfg.llm.enabled) { show_toast("LLM 未启用", true); return; }
    if (resolved_api_key(cfg.llm.api_key, cfg.llm.api_key_env, env).empty()) { show_toast("未配置 LLM Key", true); return; }
    Vocab v; try { std::error_code ec; if (std::filesystem::exists(paths.vocab_file, ec)) v = parse_vocab(read_file_text(paths.vocab_file)); } catch (...) {}
    state = 3; set_status(translate ? "正在临时翻译…" : "正在重新润色…"); update_tray_tip();
    CapsuleModel cm; cm.polishing = true; cm.translate = translate; cm.show_cancel = false; cm.elapsed_ms = 0; { std::lock_guard<std::mutex> lk(ui_mu); ui_model = cm; ui_visible = true; } post_ui();
    std::optional<std::string> app_ctx; if (cfg.llm.send_active_window_context && !e.app_name.empty()) { auto a = format_active_app_context(e.app_name, e.window_title.empty() ? std::nullopt : std::optional<std::string>(e.window_title)); if (!a.empty()) app_ctx = a; }
    OutputMode mode = translate ? OutputMode::TranslateToEnglish : OutputMode::Polish;
    auto r = llm_call(cfg, v, mode, e.raw_text, app_ctx, std::nullopt, std::nullopt, "", "", env, cancel_flag);
    if (r.ok) {
        if (translate) { copy_text(r.text); show_toast("英文译文已复制（原记录未改动）"); }
        else { HistoryEntry upd = e; upd.polished_text = r.text; upd.status = "completed"; upd.output_mode = "polish"; upd.error_message.clear(); upd.polish_latency_ms = r.elapsed_ms; if (upd.asr_warning.rfind("润色失败", 0) == 0) upd.asr_warning.clear(); try { history->upsert(upd); } catch (const std::exception& ex) { logger.error(ex.what()); } copy_text(r.text); show_toast("已重新润色并复制"); }
    } else { logger.event("llm.failed", {{"msg", r.error}}); show_toast(translate ? "临时翻译失败，原记录未改动" : "重新润色失败，原记录未改动", true); }
    state = 0; set_status("空闲"); update_tray_tip(); std::this_thread::sleep_for(800ms); { std::lock_guard<std::mutex> lk(ui_mu); ui_visible = false; } post_ui();
}
void App::run_controller() {
    for (;;) { Command cmd{}; { std::unique_lock<std::mutex> lk(mu); cv.wait(lk, [this]() { return !queue.empty() || shutdown_requested; }); if (shutdown_requested && queue.empty()) break; cmd = queue.front(); queue.pop_front(); }
        if (cmd.type == Command::Shutdown) { if (state.load() == 2) { cancel_flag = true; } shutdown_requested = true; break; }
        if (cmd.type == Command::Start || cmd.type == Command::StartEn) { int st = state.load(); if (st != 0) continue; OutputMode mode = cmd.type == Command::StartEn ? OutputMode::TranslateToEnglish : OutputMode::Polish; std::string err; if (!start_session(mode, &err)) { show_toast(err, true); set_error(err); update_tray_tip(); state = 0; } }
        else if (cmd.type == Command::Stop || cmd.type == Command::Cancel) { /* handled inside record_loop queue polling; ignore here */ }
        else if (cmd.type == Command::RetryPolish || cmd.type == Command::TempTranslate) { if (state.load() == 0) run_retry(cmd.sid, cmd.type == Command::TempTranslate); }
    }
}

static void show_console_text(const std::string& s) { HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE); if (h && h != INVALID_HANDLE_VALUE) { DWORD w = 0; WriteFile(h, s.data(), (DWORD)s.size(), &w, nullptr); } }

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) { int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc); for (int i = 1; i < argc; ++i) { std::wstring a = argv[i]; if (a == L"--version" || a == L"-V") { AttachConsole(ATTACH_PARENT_PROCESS); show_console_text("echo-win32 1.2.1\n"); LocalFree(argv); return 0; } if (a == L"--help" || a == L"-h") { AttachConsole(ATTACH_PARENT_PROCESS); show_console_text("echo-win32 1.2.1 — Echo for Windows native Win32\n用法: echo-win32.exe [--version] [--help]\n"); LocalFree(argv); return 0; } } LocalFree(argv);
    auto boot_env = get_process_env(); std::wstring mutex_name = L"Local\\EchoWin32"; if (boot_env.count("ECHO_APP_MUTEX") && !boot_env["ECHO_APP_MUTEX"].empty()) mutex_name = wide_from_utf8(boot_env["ECHO_APP_MUTEX"]);
    HANDLE mutex = CreateMutexW(nullptr, TRUE, mutex_name.c_str()); if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) { if (mutex) CloseHandle(mutex); return 0; } CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    App app; g_app = &app; app.instance = instance; app.single_mutex = mutex; auto env = get_process_env(); app.paths = resolve_data_paths(env); app.synthetic = env.count("ECHO_APP_AUDIO") && iequals(env["ECHO_APP_AUDIO"], "synthetic"); app.copy_only = env.count("ECHO_APP_COPY_ONLY") && (env["ECHO_APP_COPY_ONLY"] == "1" || iequals(env["ECHO_APP_COPY_ONLY"], "true"));
    app.logger.init(app.paths.logs_dir); ConfigLoad cl = load_config_file(app.paths.config_file); app.cfg = cl.config; app.first_run = !cl.existed; app.config_valid = cl.error.empty(); app.config_error = cl.error; if (!app.config_valid) { app.set_error("配置错误: " + cl.error); } ensure_data_dirs(app.paths, app.cfg); app.history = std::make_unique<HistoryStore>(app.paths); { std::string me; recover_endpoint_mute_on_startup(app.paths.mute_journal, &me); } try { recover_promotions(app.paths); } catch (...) {}
    WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc); wc.lpfnWndProc = host_proc; wc.hInstance = instance; wc.lpszClassName = HOST_CLASS; RegisterClassExW(&wc);
    app.host = CreateWindowExW(WS_EX_TOOLWINDOW, HOST_CLASS, APP_TITLE, WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr); if (!app.host) return 1; app.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (!app.capsule.create(instance, [&app]() { app.cancel_flag = true; app.enqueue({Command::Cancel, 0}); })) { app.logger.error("胶囊窗口创建失败"); } app.watcher.start(); app.tray_add(); app.register_hotkeys(); app.set_status("空闲"); app.update_tray_tip(); app.controller = std::thread([&app]() { app.run_controller(); }); if (app.first_run) { app.show_toast("Echo 已就绪：Win+Alt+E 中文听写，Win+Shift+E 英文直译。图标可能在 Win11 托盘溢出区：设置 > 个性化 > 任务栏 > 其他系统托盘图标"); }
    if (env.count("ECHO_APP_STDIN") && (env["ECHO_APP_STDIN"] == "1" || iequals(env["ECHO_APP_STDIN"], "true"))) { std::thread([&app]() { std::string line; while (std::getline(std::cin, line)) { if (line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) line.erase(0, 3); line = trim(line); app.logger.event("stdin.command", {{"len", std::to_string(line.size())}}); if (line == "start") app.enqueue({Command::Start, 0}); else if (line == "start-en") app.enqueue({Command::StartEn, 0}); else if (line == "stop") app.enqueue({Command::Stop, 0}); else if (line == "cancel") { app.cancel_flag = true; app.enqueue({Command::Cancel, 0}); } else if (line == "quit") { app.enqueue({Command::Shutdown, 0}); PostMessageW(app.host, WM_APP_QUIT, 0, 0); break; } else if (line == "status") { show_console_text("state=" + std::to_string(app.state.load()) + "\n"); } } }).detach(); }
    if (env.count("ECHO_APP_QUIT_AFTER_SECS")) { int secs = std::max(1, std::atoi(env["ECHO_APP_QUIT_AFTER_SECS"].c_str())); std::thread([&app, secs]() { std::this_thread::sleep_for(std::chrono::seconds(secs)); app.enqueue({Command::Shutdown, 0}); PostMessageW(app.host, WM_APP_QUIT, 0, 0); }).detach(); }
    app.logger.event("app.ready"); app.run_ui();
    app.shutdown_requested = true; app.cv.notify_all(); app.enqueue({Command::Shutdown, 0}); if (app.controller.joinable()) app.controller.join(); app.watcher.stop(); app.unregister_hotkeys(); app.tray_remove(); app.capsule.destroy(); if (app.icon_normal) DestroyIcon(app.icon_normal); if (app.icon_alert) DestroyIcon(app.icon_alert); if (mutex) CloseHandle(mutex); g_app = nullptr; return 0;
}
