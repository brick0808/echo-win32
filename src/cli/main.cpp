#include "core/echo_core.h"
#include "platform/platform.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <cstdio>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace echo;

static HANDLE out_handle() { return GetStdHandle(STD_OUTPUT_HANDLE); }
static HANDLE err_handle() { return GetStdHandle(STD_ERROR_HANDLE); }
static void write_h(HANDLE h, const std::string& s) { DWORD w = 0; if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, s.data(), (DWORD)s.size(), &w, nullptr); }
static void out(const std::string& s) { write_h(out_handle(), s); }
static void err(const std::string& s) { write_h(err_handle(), s); }
static void usage() { out("echo-win32-cli 1.2.1 — Echo for Windows native diagnostics\n用法:\n  echo-win32-cli doctor\n  echo-win32-cli history [--all]\n  echo-win32-cli polish [--translate] [--app <名称>] <文本>\n  echo-win32-cli replay [--fast] [--no-polish | --translate] [--verbose] [--save-history | --no-history] <wav|pcm>\n  echo-win32-cli help\n"); }
static int usage_error(const std::string& msg) { err("参数错误: " + msg + "\n"); usage(); err(""); return 2; }

struct Loaded { Config cfg; DataPaths paths; std::map<std::string, std::string> env; bool existed = false; };
static Loaded load_env_config(std::string* error) { Loaded l; l.env = get_process_env(); l.paths = resolve_data_paths(l.env); ConfigLoad cl = load_config_file(l.paths.config_file); l.cfg = cl.config; l.existed = cl.existed; if (!cl.error.empty() && error) *error = cl.error; return l; }
static std::string key_status(const std::string& key) { return key.empty() ? "未配置" : ("已配置（长度 " + std::to_string(key.size()) + "）"); }

static int cmd_doctor(const Loaded& l, const std::string& cfg_err) {
    if (!cfg_err.empty()) { err("配置错误: " + sanitize_diagnostic(cfg_err) + "\n"); return 1; }
    std::string asr_key = resolved_api_key(l.cfg.asr.api_key, l.cfg.asr.api_key_env, l.env); std::string llm_key = resolved_api_key(l.cfg.llm.api_key, l.cfg.llm.api_key_env, l.env);
    std::string vstate = "尚未创建"; size_t vcount = 0; std::error_code ec; if (std::filesystem::exists(l.paths.vocab_file, ec)) { try { Vocab v = parse_vocab(read_file_text(l.paths.vocab_file)); vcount = v.terms.size(); vstate = "可读"; } catch (...) { vstate = "不可读"; } }
    std::string s; s += "配置: " + std::string(l.existed ? "已加载" : "尚未创建（使用默认值）") + "\n"; s += "数据目录: " + utf8_from_wide(l.paths.root.wstring()) + "\n"; s += "ASR 端点: " + redact_url(l.cfg.asr.endpoint) + "\n"; s += "ASR Key: " + key_status(asr_key) + "\n"; s += "LLM: " + std::string(l.cfg.llm.enabled ? "启用" : "关闭") + " / " + redact_url(l.cfg.llm.base_url) + "\n"; s += "LLM Key: " + key_status(llm_key) + "\n"; s += "词表: " + vstate + "（" + std::to_string(vcount) + " 条术语）\n"; s += "主热键: " + l.cfg.hotkey.key + " [" + join(l.cfg.hotkey.modifiers, "+") + "]\n"; s += "翻译热键: " + (l.cfg.translate_hotkey ? (*l.cfg.translate_hotkey).key + " [" + join(l.cfg.translate_hotkey->modifiers, "+") + "]" : "已关闭") + "\n"; out(s); return 0;
}
static int cmd_history(const Loaded& l, bool all, const std::string& cfg_err) {
    if (!cfg_err.empty()) { err("配置错误: " + sanitize_diagnostic(cfg_err) + "\n"); return 1; }
    HistoryStore hs(l.paths); std::vector<HistoryEntry> v; try { v = hs.load(); } catch (const std::exception& e) { err(std::string("读取历史失败: ") + sanitize_diagnostic(e.what()) + "\n"); return 1; }
    if (v.empty()) { out("暂无历史记录\n"); return 0; }
    size_t n = all ? v.size() : std::min<size_t>(20, v.size()); std::string s; for (size_t i = 0; i < n; ++i) { auto& e = v[i]; std::string text = e.polished_text.empty() ? e.raw_text : e.polished_text; text = replace_all(replace_all(text, "\r", " "), "\n", " "); s += e.created_at + "  [" + e.status + "]  " + truncate_graphemes(text, 60) + "\n"; }
    if (!all && v.size() > 20) s += "（共 " + std::to_string(v.size()) + " 条，使用 --all 显示全部）\n"; out(s); return 0;
}

struct LlmCallResult { bool ok = false; std::string text; std::string error; };
static LlmCallResult call_llm(const Config& cfg, const Vocab& vocab, OutputMode mode, const std::string& raw, const std::optional<std::string>& app, const std::map<std::string, std::string>& env) {
    LlmCallResult r; try {
        std::string key = resolved_api_key(cfg.llm.api_key, cfg.llm.api_key_env, env); if (key.empty()) throw EchoError("llm", "未配置 LLM Key");
        std::string sys = system_prompt(vocab, mode); std::string user = user_prompt(raw, app, std::nullopt, std::nullopt, "", "", mode); std::string body = build_llm_request_body(cfg.llm, sys, user); std::string base = validate_llm_base_url(cfg.llm.base_url); std::string url = base + "/chat/completions";
        std::map<std::string, std::string> headers; headers["Content-Type"] = "application/json"; headers["Accept"] = "text/event-stream"; headers["Authorization"] = "Bearer " + key; std::string sid = new_uuid(); for (auto& kv : cfg.llm.headers) headers[kv.first] = replace_all(replace_all(kv.second, "{sessionId}", sid), "{version}", "1.2.1");
        std::atomic<bool> cancel{false}; SseLineBuffer lb; SseAccumulator acc; std::string raw_body; std::string herr;
        int status = http_post_stream(url, headers, body, (int)(cfg.llm.timeout_seconds * 1000.0), &cancel, [&](const char* d, size_t n) { raw_body.append(d, n); auto lines = lb.append(d, n); for (auto& line : lines) { if (!acc.feed_line(line)) return false; } return true; }, &herr);
        if (status < 0) throw EchoError("llm", herr.empty() ? "LLM 请求失败" : herr); if (status != 200) throw EchoError("llm", "LLM 接口返回 HTTP " + std::to_string(status));
        if (auto last = lb.finish()) acc.feed_line(*last); if (acc.content.empty() && !acc.done) { acc.content = extract_non_sse_content(raw_body); acc.done = true; } if (!acc.finish()) throw EchoError("llm", acc.error); r.text = trim(acc.content); r.ok = true;
    } catch (const std::exception& e) { r.error = sanitize_diagnostic(e.what(), {resolved_api_key(cfg.llm.api_key, cfg.llm.api_key_env, env)}); }
    return r;
}
static int cmd_polish(const Loaded& l, bool translate, const std::optional<std::string>& app, const std::string& text, const std::string& cfg_err) {
    if (!cfg_err.empty()) { err("配置错误: " + sanitize_diagnostic(cfg_err) + "\n"); return 1; }
    if (trim(text).empty()) return usage_error("文本不能为空");
    Vocab v; try { std::error_code ec; if (std::filesystem::exists(l.paths.vocab_file, ec)) v = parse_vocab(read_file_text(l.paths.vocab_file)); } catch (...) {}
    auto r = call_llm(l.cfg, v, translate ? OutputMode::TranslateToEnglish : OutputMode::Polish, text, app, l.env); if (!r.ok) { err("LLM 调用失败: " + r.error + "\n"); return 1; } out(r.text + "\n"); return 0;
}

struct WavData { std::vector<uint8_t> pcm; };
static bool read_pcm_input(const std::filesystem::path& p, WavData& w, std::string* error) {
    try { auto bytes = read_file_bytes(p); if (bytes.size() >= 12 && memcmp(bytes.data(), "RIFF", 4) == 0 && memcmp(bytes.data() + 8, "WAVE", 4) == 0) { size_t off = 12; bool fmt_ok = false; while (off + 8 <= bytes.size()) { uint32_t sz = 0; memcpy(&sz, bytes.data() + off + 4, 4); std::string id((const char*)bytes.data() + off, 4); if (id == "fmt " && sz >= 16) { uint16_t fmt = 0, ch = 0, bits = 0; uint32_t rate = 0; memcpy(&fmt, bytes.data() + off + 8, 2); memcpy(&ch, bytes.data() + off + 10, 2); memcpy(&rate, bytes.data() + off + 12, 4); memcpy(&bits, bytes.data() + off + 22, 2); if (fmt != 1 || ch != 1 || rate != 16000 || bits != 16) { if (error) *error = "WAV 必须为 16 kHz 单声道 PCM16"; return false; } fmt_ok = true; } else if (id == "data") { if (!fmt_ok) { if (error) *error = "WAV 缺少 fmt 块"; return false; } size_t end = std::min(bytes.size(), off + 8 + (size_t)sz); w.pcm.assign(bytes.begin() + off + 8, bytes.begin() + end); return true; } off += 8 + sz + (sz & 1); } if (error) *error = "WAV 缺少 data 块"; return false; } w.pcm = std::move(bytes); return true; } catch (const std::exception& e) { if (error) *error = e.what(); return false; }
}
static bool run_replay_asr(const Config& cfg, const Vocab& vocab, const WavData& wav, bool fast, std::string* text, bool* warning, std::string* error) {
    auto env = get_process_env(); std::string key = resolved_api_key(cfg.asr.api_key, cfg.asr.api_key_env, env); if (key.empty()) { if (error) *error = "未配置 ASR Key"; return false; }
    WinHttpWebSocket ws; std::map<std::string, std::string> headers; headers["Authorization"] = "Bearer " + key; headers["OpenAI-Beta"] = "realtime=v1"; if (!ws.connect(cfg.asr.endpoint, headers, error)) return false;
    if (!ws.send_text(build_asr_session_update(cfg.asr, vocab_corpus(vocab)), error)) return false;
    TranscriptAccumulator acc; bool finished = false; std::atomic<bool> failed{false}; std::string recv_err; std::mutex mu; std::condition_variable cv;
    std::thread receiver([&]() { for (;;) { std::string msg, e; int r = ws.recv_text(&msg, &e); if (r <= 0) { if (r < 0) { std::lock_guard<std::mutex> lk(mu); failed = true; recv_err = e; } break; } if (msg.find("\"session.finished\"") != std::string::npos) { std::lock_guard<std::mutex> lk(mu); finished = true; cv.notify_all(); break; } acc.apply_event_json(msg); } });
    std::this_thread::sleep_for(std::chrono::milliseconds(150)); size_t total = wav.pcm.size(); size_t pos = 0; while (pos < total) { size_t n = std::min<size_t>(ASR_CHUNK_BYTES, total - pos); if (!ws.send_text(build_asr_audio_append(wav.pcm.data() + pos, n), error)) { failed = true; break; } pos += n; if (!fast) std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
    if (!failed.load()) { std::vector<uint8_t> zeros(ASR_TAIL_SILENCE_BYTES, 0); for (size_t off = 0; off < zeros.size(); off += ASR_CHUNK_BYTES) ws.send_text(build_asr_audio_append(zeros.data() + off, ASR_CHUNK_BYTES), error); ws.send_text(build_asr_session_finish(), error); { std::unique_lock<std::mutex> lk(mu); cv.wait_for(lk, std::chrono::seconds(6), [&]() { return finished || failed.load(); }); } }
    ws.close(); if (receiver.joinable()) receiver.join(); acc.flush_partial_as_segment(); if (text) *text = acc.final_text(); bool warn = acc.protocol_warning || failed.load() || !finished || !recv_err.empty(); if (warning) *warning = warn; if (!finished && error && error->empty()) *error = failed.load() && !recv_err.empty() ? recv_err : "ASR 收尾超时"; return finished || !text->empty();
}
static int cmd_replay(const Loaded& l, bool fast, bool no_polish, bool translate, bool verbose, bool save_history, bool no_history, const std::string& file, const std::string& cfg_err) {
    (void)no_history; if (!cfg_err.empty()) { err("配置错误: " + sanitize_diagnostic(cfg_err) + "\n"); return 1; }
    WavData wav; std::string error; if (!read_pcm_input(std::filesystem::path(wide_from_utf8(file)), wav, &error)) { err("读取输入失败: " + error + "\n"); return 1; } if (wav.pcm.empty()) { err("输入没有音频数据\n"); return 1; }
    Vocab vocab; try { std::error_code ec; if (std::filesystem::exists(l.paths.vocab_file, ec)) vocab = parse_vocab(read_file_text(l.paths.vocab_file)); } catch (...) {}
    std::string raw; bool warn = false; auto t0 = std::chrono::steady_clock::now(); bool asr_ok = run_replay_asr(l.cfg, vocab, wav, fast, &raw, &warn, &error);
    if (verbose) err("ASR 耗时 " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()) + " ms");
    if (!asr_ok) { err("ASR 失败: " + sanitize_diagnostic(error) + "\n"); return 1; }
    std::string final_text = raw; bool ok = true; if (!no_polish && l.cfg.llm.enabled && !trim(raw).empty()) { auto r = call_llm(l.cfg, vocab, translate ? OutputMode::TranslateToEnglish : OutputMode::Polish, raw, std::nullopt, l.env); if (r.ok) final_text = r.text; else if (translate) { ok = false; error = r.error; final_text.clear(); } else { warn = true; if (!l.cfg.fallback_to_raw_on_polish_error) { ok = false; final_text.clear(); } } }
    if (save_history) { std::error_code ec; std::string sid = new_uuid(); std::filesystem::create_directories(l.paths.pending_dir, ec); auto wavp = l.paths.pending_dir / (sid + ".wav"); uint8_t h[44]; write_wav_header(h, (uint32_t)wav.pcm.size()); std::vector<uint8_t> bytes(h, h + 44); bytes.insert(bytes.end(), wav.pcm.begin(), wav.pcm.end()); try { write_file_bytes(wavp, bytes.data(), bytes.size()); } catch (...) {} HistoryEntry e; e.id = sid; e.created_at = now_utc_iso8601(); e.duration_seconds = wav.pcm.size() / 32000.0; e.raw_text = raw; e.polished_text = ok ? final_text : std::string(); e.audio_path = "recordings/pending/" + sid + ".wav"; e.status = ok && !trim(final_text).empty() ? "completed" : "asr_failed"; e.output_mode = output_mode_str(translate ? OutputMode::TranslateToEnglish : OutputMode::Polish); if (warn) e.asr_warning = "转写可能不完整"; if (!error.empty()) e.error_message = sanitize_diagnostic(error); try { HistoryStore hs(l.paths); hs.upsert(e); } catch (...) {} if (verbose) err("已保存历史到 " + utf8_from_wide(l.paths.root.wstring()) + "\n"); }
    if (!ok) { err("处理失败: " + sanitize_diagnostic(error) + "\n"); return 1; } if (!final_text.empty()) out(final_text + "\n"); return 0;
}

int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> a; for (int i = 1; i < argc; ++i) a.push_back(utf8_from_wide(argv[i])); if (a.empty()) { usage(); return 0; } std::string cmd = a[0];
    if (cmd == "help" || cmd == "--help" || cmd == "-h") { usage(); return 0; }
    std::string cfg_err; Loaded l = load_env_config(&cfg_err);
    if (cmd == "doctor") { if (a.size() > 1) return usage_error("doctor 不接受额外参数"); return cmd_doctor(l, cfg_err); }
    if (cmd == "history") { bool all = false; for (size_t i = 1; i < a.size(); ++i) { if (a[i] == "--all") all = true; else return usage_error("未知选项 " + a[i]); } return cmd_history(l, all, cfg_err); }
    if (cmd == "polish") { bool translate = false; std::optional<std::string> app; std::vector<std::string> text; for (size_t i = 1; i < a.size(); ++i) { if (a[i] == "--translate") translate = true; else if (a[i] == "--app") { if (i + 1 >= a.size()) return usage_error("--app 缺少值"); app = a[++i]; } else if (starts_with(a[i], "--")) return usage_error("未知选项 " + a[i]); else text.push_back(a[i]); } if (text.empty() || trim(join(text, " ")).empty()) return usage_error("缺少文本"); return cmd_polish(l, translate, app, join(text, " "), cfg_err); }
    if (cmd == "replay") { bool fast = false, no_polish = false, translate = false, verbose = false, save_history = false, no_history = false; std::string file; for (size_t i = 1; i < a.size(); ++i) { if (a[i] == "--fast") fast = true; else if (a[i] == "--no-polish") no_polish = true; else if (a[i] == "--translate") translate = true; else if (a[i] == "--verbose") verbose = true; else if (a[i] == "--save-history") save_history = true; else if (a[i] == "--no-history") no_history = true; else if (starts_with(a[i], "--")) return usage_error("未知选项 " + a[i]); else if (file.empty()) file = a[i]; else return usage_error("多余的参数"); } if (no_polish && translate) return usage_error("--no-polish 与 --translate 互斥"); if (file.empty()) return usage_error("缺少 wav/pcm 路径"); if (save_history && no_history) return usage_error("--save-history 与 --no-history 互斥"); return cmd_replay(l, fast, no_polish, translate, verbose, save_history, no_history, file, cfg_err); }
    return usage_error("未知命令 " + cmd);
}