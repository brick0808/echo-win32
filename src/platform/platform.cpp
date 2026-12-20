#include "platform/platform.h"
#include "yyjson.h"
#include <windows.h>
#include <cstdlib>
#include <winhttp.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <objbase.h>
#include <shlobj.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <wrl/client.h>
#include <tlhelp32.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <future>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace echo {

std::map<std::string, std::string> get_process_env() {
    std::map<std::string, std::string> out; LPWCH block = GetEnvironmentStringsW(); if (!block) return out;
    for (LPWCH p = block; *p; p += wcslen(p) + 1) { std::wstring line(p); auto eq = line.find(L'='); if (eq == std::wstring::npos || eq == 0) continue; out[utf8_from_wide(line.substr(0, eq))] = utf8_from_wide(line.substr(eq + 1)); }
    FreeEnvironmentStringsW(block); return out;
}
std::wstring exe_path() { wchar_t buf[32768]; DWORD n = GetModuleFileNameW(nullptr, buf, 32768); return std::wstring(buf, n); }
std::wstring exe_dir() { auto p = exe_path(); auto pos = p.find_last_of(L"\\/"); return pos == std::wstring::npos ? std::wstring() : p.substr(0, pos); }

// ---------------------------------------------------------------------------
// Logger
// ---------------------------------------------------------------------------
void Logger::init(const std::filesystem::path& logs_dir) { std::lock_guard<std::mutex> lk(mu_); dir_ = logs_dir; std::error_code ec; std::filesystem::create_directories(dir_, ec); }
void Logger::event(const std::string& name, const std::map<std::string, std::string>& fields) {
    std::lock_guard<std::mutex> lk(mu_); if (dir_.empty()) return;
    SYSTEMTIME st; GetLocalTime(&st); char date[16]; std::snprintf(date, sizeof(date), "%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
    auto file = dir_ / (std::string("echo-") + date + ".log");
    std::error_code ec; auto sz = std::filesystem::file_size(file, ec);
    if (!ec && sz > 5 * 1024 * 1024) { for (int i = 4; i >= 1; --i) { auto a = file; a += "." + std::to_string(i); auto b = file; b += "." + std::to_string(i + 1); std::filesystem::rename(a, b, ec); } auto bak = file; bak += ".1"; std::filesystem::rename(file, bak, ec); }
    std::ofstream f(file, std::ios::binary | std::ios::app); if (!f) return;
    char ts[32]; std::snprintf(ts, sizeof(ts), "%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    std::string line = std::string(ts) + " " + name; for (auto& kv : fields) line += " " + kv.first + "=" + sanitize_diagnostic(kv.second); line += "\n";
    f.write(line.data(), (std::streamsize)line.size());
}
void Logger::info(const std::string& text) { event("info", {{"msg", text}}); }
void Logger::error(const std::string& text) { event("error", {{"msg", text}}); }

// ---------------------------------------------------------------------------
// URL + WinHTTP
// ---------------------------------------------------------------------------
UrlParts parse_url(const std::string& url, bool websocket) {
    UrlParts u; std::string s = trim(url); auto pos = s.find("://"); if (pos == std::string::npos) throw EchoError("net", "URL 非法");
    u.scheme = to_lower(s.substr(0, pos)); std::string rest = s.substr(pos + 3);
    if (websocket) { if (u.scheme != "ws" && u.scheme != "wss") throw EchoError("net", "WebSocket URL 仅支持 ws/wss"); }
    else { if (u.scheme != "http" && u.scheme != "https") throw EchoError("net", "URL 仅支持 http/https"); }
    if (rest.find('@') != std::string::npos) throw EchoError("net", "URL 不允许包含凭据");
    size_t slash = rest.find_first_of("/?#"); std::string authority = rest.substr(0, slash); std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (path.empty() || path[0] == '?') path = "/" + path;
    auto colon = authority.rfind(':'); if (colon != std::string::npos && authority.find(']') == std::string::npos) { u.host = authority.substr(0, colon); u.port = (unsigned short)std::atoi(authority.substr(colon + 1).c_str()); } else u.host = authority;
    if (u.host.empty()) throw EchoError("net", "URL 缺少主机名"); if (u.port == 0) u.port = (u.scheme == "https" || u.scheme == "wss") ? 443 : 80; u.path = path; return u;
}
static HINTERNET open_session(const std::string& user_agent) {
    HINTERNET s = WinHttpOpen(wide_from_utf8(user_agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(wide_from_utf8(user_agent).c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    return s;
}
static bool add_headers(HINTERNET req, const std::map<std::string, std::string>& headers) {
    for (auto& kv : headers) { std::string line = kv.first + ": " + kv.second + "\r\n"; if (!WinHttpAddRequestHeaders(req, wide_from_utf8(line).c_str(), (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) return false; } return true;
}
static std::string winhttp_error_text(const char* where) { DWORD e = GetLastError(); return std::string(where) + " WinHTTP 错误 " + std::to_string(e); }

static HttpResponse http_post_impl(const std::string& url, const std::map<std::string, std::string>& headers, const std::string& body, int timeout_ms, std::atomic<bool>* cancel, const std::function<bool(const char*, size_t)>& on_bytes, bool stream) {
    HttpResponse out; HINTERNET session = nullptr, conn = nullptr, req = nullptr;
    try {
        UrlParts u = parse_url(url, false); bool secure = u.scheme == "https";
        session = open_session("EchoWin32/1.2.1"); if (!session) throw EchoError("net", winhttp_error_text("WinHttpOpen"));
        WinHttpSetTimeouts(session, 15000, 15000, 15000, timeout_ms);
        conn = WinHttpConnect(session, wide_from_utf8(u.host).c_str(), u.port, 0); if (!conn) throw EchoError("net", winhttp_error_text("WinHttpConnect"));
        req = WinHttpOpenRequest(conn, L"POST", wide_from_utf8(u.path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0); if (!req) throw EchoError("net", winhttp_error_text("WinHttpOpenRequest"));
        DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_NEVER; WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
        DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3; WinHttpSetOption(req, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
        if (!add_headers(req, headers)) throw EchoError("net", "请求头设置失败");
        if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0)) throw EchoError("net", winhttp_error_text("WinHttpSendRequest"));
        if (!WinHttpReceiveResponse(req, nullptr)) throw EchoError("net", winhttp_error_text("WinHttpReceiveResponse"));
        DWORD status = 0, sz = sizeof(status); WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX); out.status = (int)status;
        char buf[16384]; DWORD avail = 0, got = 0;
        for (;;) {
            if (cancel && cancel->load()) break;
            if (!WinHttpQueryDataAvailable(req, &avail)) throw EchoError("net", winhttp_error_text("WinHttpQueryDataAvailable"));
            if (avail == 0) break;
            DWORD want = std::min<DWORD>(avail, sizeof(buf)); if (!WinHttpReadData(req, buf, want, &got)) throw EchoError("net", winhttp_error_text("WinHttpReadData")); if (got == 0) break;
            if (stream) { if (on_bytes && !on_bytes(buf, got)) break; } else { out.body.append(buf, got); if (out.body.size() > 8 * 1024 * 1024) throw EchoError("net", "响应体过大"); }
        }
        if (session) WinHttpCloseHandle(session); if (conn) WinHttpCloseHandle(conn); if (req) WinHttpCloseHandle(req); return out;
    } catch (...) { if (req) WinHttpCloseHandle(req); if (conn) WinHttpCloseHandle(conn); if (session) WinHttpCloseHandle(session); throw; }
}
HttpResponse http_post_json(const std::string& url, const std::map<std::string, std::string>& headers, const std::string& body, int timeout_ms, std::atomic<bool>* cancel) {
    return http_post_impl(url, headers, body, timeout_ms, cancel, nullptr, false);
}
int http_post_stream(const std::string& url, const std::map<std::string, std::string>& headers, const std::string& body, int timeout_ms, std::atomic<bool>* cancel, const std::function<bool(const char*, size_t)>& on_bytes, std::string* error) {
    try { auto r = http_post_impl(url, headers, body, timeout_ms, cancel, on_bytes, true); return r.status; } catch (const std::exception& e) { if (error) *error = sanitize_diagnostic(e.what()); return -1; }
}

bool WinHttpWebSocket::connect(const std::string& url, const std::map<std::string, std::string>& headers, std::string* error) {
    close(); closing_ = false; UrlParts u; try { u = parse_url(url, true); } catch (const std::exception& e) { if (error) *error = e.what(); return false; }
    bool secure = u.scheme == "wss";
    session_ = open_session("EchoWin32/1.2.1"); if (!session_) { if (error) *error = winhttp_error_text("WinHttpOpen"); return false; }
    WinHttpSetTimeouts(session_, 15000, 15000, 15000, 30000);
    connect_ = WinHttpConnect(session_, wide_from_utf8(u.host).c_str(), u.port, 0); if (!connect_) { if (error) *error = winhttp_error_text("WinHttpConnect"); close(); return false; }
    request_ = WinHttpOpenRequest(connect_, L"GET", wide_from_utf8(u.path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0); if (!request_) { if (error) *error = winhttp_error_text("WinHttpOpenRequest"); close(); return false; }
    DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3; WinHttpSetOption(request_, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
    if (!add_headers(request_, headers)) { if (error) *error = "WebSocket 请求头设置失败"; close(); return false; }
    if (!WinHttpSetOption(request_, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) { if (error) *error = winhttp_error_text("WinHttpSetOption(UPGRADE)"); close(); return false; }
    if (!WinHttpSendRequest(request_, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0)) { if (error) *error = winhttp_error_text("WinHttpSendRequest"); close(); return false; }
    if (!WinHttpReceiveResponse(request_, nullptr)) { if (error) *error = winhttp_error_text("WinHttpReceiveResponse"); close(); return false; }
    DWORD status = 0, sz = sizeof(status); WinHttpQueryHeaders(request_, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    if (status != 101) { if (error) *error = "WebSocket 握手失败 HTTP " + std::to_string(status); close(); return false; }
    void* ws = WinHttpWebSocketCompleteUpgrade(request_, 0); if (!ws) { if (error) *error = winhttp_error_text("WinHttpWebSocketCompleteUpgrade"); close(); return false; }
    ws_ = ws; WinHttpCloseHandle(request_); request_ = nullptr; return true;
}
bool WinHttpWebSocket::send_text(const std::string& text, std::string* error) {
    std::lock_guard<std::mutex> lk(mu_); if (!ws_ || closing_) { if (error) *error = "WebSocket 未连接"; return false; }
    DWORD e = WinHttpWebSocketSend(ws_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (PVOID)text.data(), (DWORD)text.size()); if (e != ERROR_SUCCESS) { if (error) *error = "WebSocket 发送失败 " + std::to_string(e); return false; } return true;
}
int WinHttpWebSocket::recv_text(std::string* out, std::string* error) {
    out->clear(); char buf[32768];
    for (;;) {
        void* ws = nullptr; { std::lock_guard<std::mutex> lk(mu_); ws = ws_; } if (!ws) { if (error) *error = "WebSocket 未连接"; return -1; }
        DWORD got = 0; WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        DWORD e = WinHttpWebSocketReceive(ws, buf, sizeof(buf), &got, &type);
        if (e != ERROR_SUCCESS) { if (closing_.load()) return 0; if (error) *error = "WebSocket 接收失败 " + std::to_string(e); return -1; }
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) return 0;
        out->append(buf, got);
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) return 1;
    }
}
void WinHttpWebSocket::close() {
    closing_ = true; void* ws = nullptr; { std::lock_guard<std::mutex> lk(mu_); ws = ws_; ws_ = nullptr; }
    if (ws) { WinHttpWebSocketClose(ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0); WinHttpCloseHandle(ws); }
    if (request_) { WinHttpCloseHandle(request_); request_ = nullptr; } if (connect_) { WinHttpCloseHandle(connect_); connect_ = nullptr; } if (session_) { WinHttpCloseHandle(session_); session_ = nullptr; }
}

// ---------------------------------------------------------------------------
// WASAPI capture
// ---------------------------------------------------------------------------
AudioCapture::~AudioCapture() { stop(); }
std::string AudioCapture::error() const { std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(err_mu_)); return error_; }
std::string AudioCapture::start(const std::function<void(const int16_t*, size_t)>& on_pcm) {
    stop(); on_pcm_ = on_pcm; error_.clear(); stop_requested_ = false; running_ = false;
    auto ready = std::make_shared<std::promise<std::string>>(); auto fut = ready->get_future();
    thread_ = std::thread([this, ready]() {
        std::string init_err; HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); bool co_init = SUCCEEDED(hr);
        ComPtr<IMMDeviceEnumerator> enumerator; ComPtr<IMMDevice> device; ComPtr<IAudioClient> client; ComPtr<IAudioCaptureClient> capture; HANDLE event = nullptr;
        do {
            hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)); if (FAILED(hr)) { init_err = "无法创建音频设备枚举器"; break; }
            hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device); if (FAILED(hr)) { init_err = "未找到可用的默认麦克风"; break; }
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client); if (FAILED(hr)) { init_err = "无法打开默认麦克风"; break; }
            WAVEFORMATEX fmt{}; fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 1; fmt.nSamplesPerSec = 16000; fmt.wBitsPerSample = 16; fmt.nBlockAlign = 2; fmt.nAvgBytesPerSec = 32000; fmt.cbSize = 0;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 200000, 0, &fmt, nullptr);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) { init_err = "麦克风设备不可用"; break; }
            if (FAILED(hr)) { init_err = hr == E_ACCESSDENIED ? "Windows 麦克风隐私设置拒绝桌面应用访问" : "无法初始化麦克风（0x" + hex_encode((const uint8_t*)&hr, sizeof(hr)) + "）"; break; }
            hr = client->GetService(IID_PPV_ARGS(&capture)); if (FAILED(hr)) { init_err = "无法读取麦克风音频流"; break; }
            event = CreateEventW(nullptr, FALSE, FALSE, nullptr); if (!event || FAILED(client->SetEventHandle(event))) { init_err = "无法启动麦克风事件"; break; }
            hr = client->Start(); if (FAILED(hr)) { init_err = "无法开始麦克风采集"; break; }
        } while (false);
        if (!init_err.empty()) { if (event) CloseHandle(event); if (capture) capture.Reset(); if (client) client.Reset(); if (device) device.Reset(); if (enumerator) enumerator.Reset(); if (co_init) CoUninitialize(); running_ = false; { std::lock_guard<std::mutex> lk(err_mu_); error_ = init_err; } ready->set_value(init_err); return; }
        running_ = true; ready->set_value("");
        while (!stop_requested_.load()) {
            DWORD w = WaitForSingleObject(event, 100); if (w != WAIT_OBJECT_0) continue;
            for (;;) {
                UINT32 packet = 0; hr = capture->GetNextPacketSize(&packet); if (FAILED(hr) || packet == 0) break;
                BYTE* data = nullptr; UINT32 frames = 0; DWORD flags = 0; hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr); if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
                if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) { std::lock_guard<std::mutex> lk(err_mu_); error_ = "采集中断：麦克风设备已失效"; stop_requested_ = true; break; }
                if (FAILED(hr)) { std::lock_guard<std::mutex> lk(err_mu_); error_ = "读取麦克风数据失败"; stop_requested_ = true; break; }
                std::vector<int16_t> pcm(frames, 0);
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data) { if (frames) std::memcpy(pcm.data(), data, (size_t)frames * 2); }
                capture->ReleaseBuffer(frames); if (!pcm.empty() && on_pcm_) on_pcm_(pcm.data(), pcm.size());
            }
        }
        client->Stop(); if (event) CloseHandle(event); if (capture) capture.Reset(); if (client) client.Reset(); if (device) device.Reset(); if (enumerator) enumerator.Reset(); if (co_init) CoUninitialize(); running_ = false;
    });
    if (fut.wait_for(std::chrono::seconds(3)) == std::future_status::timeout) { stop(); return "启动麦克风采集超时"; }
    return fut.get();
}
void AudioCapture::stop() { stop_requested_ = true; if (thread_.joinable()) thread_.join(); running_ = false; }

// ---------------------------------------------------------------------------
// Mute + journal
// ---------------------------------------------------------------------------
static bool read_mute_journal(const std::filesystem::path& p, std::string& endpoint_id, bool& original_muted, uint64_t& changed_at, uint32_t& pid) {
    try { std::string js = read_file_text(p); yyjson_doc* d = yyjson_read(js.data(), js.size(), 0); if (!d) return false; auto* r = yyjson_doc_get_root(d); const auto* e = yyjson_obj_get(r, "endpoint_id"); const auto* o = yyjson_obj_get(r, "original_muted"); const auto* c = yyjson_obj_get(r, "changed_at"); const auto* pi = yyjson_obj_get(r, "pid"); bool ok = e && yyjson_is_str(e) && o && yyjson_is_bool(o); if (ok) { endpoint_id.assign(yyjson_get_str(e), yyjson_get_len(e)); original_muted = yyjson_get_bool(o); changed_at = c ? (uint64_t)yyjson_get_num(c) : 0; pid = pi ? (uint32_t)yyjson_get_num(pi) : 0; } yyjson_doc_free(d); return ok; } catch (...) { return false; }
}
static void write_mute_journal(const std::filesystem::path& p, const std::string& endpoint_id, bool original_muted) {
    std::error_code ec; std::filesystem::create_directories(p.parent_path(), ec);
    std::string js = "{\n  \"version\": 1,\n  \"endpoint_id\": \"" + replace_all(endpoint_id, "\\", "\\\\") + "\",\n  \"original_muted\": " + (original_muted ? "true" : "false") + ",\n  \"changed_at\": " + std::to_string((uint64_t)now_unix_ms()) + ",\n  \"pid\": " + std::to_string(GetCurrentProcessId()) + "\n}\n";
    auto tmp = p; tmp += ".tmp"; write_file_bytes(tmp, js.data(), js.size()); MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
static bool endpoint_volume_by_id(const std::string& id, ComPtr<IAudioEndpointVolume>& out) {
    ComPtr<IMMDeviceEnumerator> en; if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return false;
    ComPtr<IMMDevice> dev; if (!id.empty()) { if (FAILED(en->GetDevice(wide_from_utf8(id).c_str(), &dev))) return false; } else { if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return false; }
    return SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)&out));
}
bool mute_default_endpoint(const std::filesystem::path& journal, std::string* error) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); bool co = SUCCEEDED(hr);
    ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev; ComPtr<IAudioEndpointVolume> vol;
    do {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) { if (error) *error = "无法打开音频输出设备"; break; }
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) { if (error) *error = "未找到默认输出设备"; break; }
        if (FAILED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)&vol))) { if (error) *error = "无法控制输出静音"; break; }
        BOOL muted = FALSE; if (FAILED(vol->GetMute(&muted))) { if (error) *error = "无法读取输出静音状态"; break; } if (muted) break; // already muted: nothing to change
        LPWSTR id = nullptr; if (FAILED(dev->GetId(&id)) || !id) { if (error) *error = "无法读取输出设备标识"; break; } std::string endpoint_id = utf8_from_wide(id); CoTaskMemFree(id);
        try { write_mute_journal(journal, endpoint_id, false); } catch (...) { if (error) *error = "无法写入静音恢复日志"; break; }
        if (FAILED(vol->SetMute(TRUE, nullptr))) { std::error_code ec; std::filesystem::remove(journal, ec); if (error) *error = "静音输出设备失败"; break; }
        if (co) CoUninitialize(); return true;
    } while (false);
    if (co) CoUninitialize(); return false;
}
bool restore_endpoint_mute(const std::filesystem::path& journal, std::string* error) {
    std::string endpoint_id; bool original_muted = false; uint64_t changed_at = 0; uint32_t pid = 0; if (!read_mute_journal(journal, endpoint_id, original_muted, changed_at, pid)) return true;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); bool co = SUCCEEDED(hr);
    ComPtr<IAudioEndpointVolume> vol; bool ok = false;
    if (endpoint_volume_by_id(endpoint_id, vol)) { BOOL muted = FALSE; if (SUCCEEDED(vol->GetMute(&muted))) { if (muted) vol->SetMute(original_muted ? TRUE : FALSE, nullptr); ok = true; } }
    if (ok) { std::error_code ec; std::filesystem::remove(journal, ec); } else if (error) *error = "无法恢复输出静音状态（端点可能已变化）";
    if (co) CoUninitialize(); return ok;
}
bool recover_endpoint_mute_on_startup(const std::filesystem::path& journal, std::string* error) { return restore_endpoint_mute(journal, error); }

// ---------------------------------------------------------------------------
// Clipboard
// ---------------------------------------------------------------------------
static bool clipboard_open_retry() { for (int i = 0; i < 8; ++i) { if (OpenClipboard(nullptr)) return true; Sleep(15); } return false; }
static bool is_unsafe_format(UINT fmt) { switch (fmt) { case CF_METAFILEPICT: case CF_ENHMETAFILE: case CF_OWNERDISPLAY: case CF_DSPBITMAP: case CF_DSPMETAFILEPICT: case CF_DSPENHMETAFILE: case CF_PALETTE: return true; default: return false; } }
static bool copy_hglobal(HANDLE h, std::vector<uint8_t>& out) { if (!h) return false; SIZE_T sz = GlobalSize(h); if (sz == 0 || sz > 32 * 1024 * 1024) return false; void* p = GlobalLock(h); if (!p) return false; out.resize(sz); std::memcpy(out.data(), p, sz); GlobalUnlock(h); return true; }
static bool bitmap_to_dib(HBITMAP bmp, std::vector<uint8_t>& out) { if (!bmp) return false; BITMAP bm{}; if (!GetObjectW(bmp, sizeof(bm), &bm)) return false; BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = bm.bmWidth; bi.bmiHeader.biHeight = bm.bmHeight; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB; HDC dc = GetDC(nullptr); if (!dc) return false; int lines = GetDIBits(dc, bmp, 0, (UINT)bm.bmHeight, nullptr, &bi, DIB_RGB_COLORS); if (lines <= 0) { ReleaseDC(nullptr, dc); return false; } out.resize(sizeof(BITMAPINFOHEADER) + (size_t)lines * (size_t)((bm.bmWidth * 4 + 3) & ~3)); std::memcpy(out.data(), &bi.bmiHeader, sizeof(BITMAPINFOHEADER)); int got = GetDIBits(dc, bmp, 0, (UINT)bm.bmHeight, out.data() + sizeof(BITMAPINFOHEADER), &bi, DIB_RGB_COLORS); ReleaseDC(nullptr, dc); return got > 0; }
ClipSnapshot snapshot_clipboard() {
    ClipSnapshot snap; if (!clipboard_open_retry()) { snap.complete = false; snap.issue = "无法打开剪贴板"; return snap; }
    UINT fmt = 0; while ((fmt = EnumClipboardFormats(fmt)) != 0) {
        if (is_unsafe_format(fmt)) { snap.complete = false; snap.issue = "含无法安全恢复的格式"; continue; }
        wchar_t name[256]{}; int n = GetClipboardFormatNameW(fmt, name, 255); std::wstring wname = n > 0 ? std::wstring(name, n) : L"";
        if (wname == L"ExcludeClipboardContentFromMonitorProcessing" || wname == L"CanIncludeInClipboardHistory" || wname == L"CanUploadToCloudClipboard") continue;
        HANDLE h = GetClipboardData(fmt); if (!h) { snap.complete = false; snap.issue = "读取剪贴板格式失败"; continue; }
        ClipFormat cf; cf.format = fmt; cf.name = wname; bool ok = false;
        if (fmt == CF_BITMAP) { ok = bitmap_to_dib((HBITMAP)h, cf.data); cf.format = CF_DIB; if (!ok) { snap.complete = false; snap.issue = "无法复制位图"; continue; } }
        else ok = copy_hglobal(h, cf.data);
        if (!ok) { snap.complete = false; snap.issue = "无法读取剪贴板数据"; continue; } snap.formats.push_back(std::move(cf));
    } snap.seq = GetClipboardSequenceNumber(); CloseClipboard(); return snap;
}
static bool put_hglobal(UINT fmt, const void* data, size_t len) { HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, len ? len : 1); if (!g) return false; void* p = GlobalLock(g); if (!p) { GlobalFree(g); return false; } if (len) std::memcpy(p, data, len); GlobalUnlock(g); if (!SetClipboardData(fmt, g)) { GlobalFree(g); return false; } return true; }
bool restore_clipboard(const ClipSnapshot& snap, std::string* error) {
    if (!clipboard_open_retry()) { if (error) *error = "无法打开剪贴板"; return false; }
    if (!EmptyClipboard()) { CloseClipboard(); if (error) *error = "无法清空剪贴板"; return false; }
    for (auto& cf : snap.formats) { UINT fmt = cf.name.empty() ? cf.format : RegisterClipboardFormatW(cf.name.c_str()); if (!fmt) continue; put_hglobal(fmt, cf.data.data(), cf.data.size()); }
    CloseClipboard(); return true;
}
bool write_clipboard_text(const std::string& utf8_text, bool exclude_from_history, uint32_t* out_seq, std::string* error) {
    std::wstring w = wide_from_utf8(utf8_text); if (!clipboard_open_retry()) { if (error) *error = "无法打开剪贴板"; return false; }
    if (!EmptyClipboard()) { CloseClipboard(); if (error) *error = "无法清空剪贴板"; return false; }
    bool ok = put_hglobal(CF_UNICODETEXT, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    if (ok && exclude_from_history) { const wchar_t* names[] = {L"ExcludeClipboardContentFromMonitorProcessing", L"CanIncludeInClipboardHistory", L"CanUploadToCloudClipboard"}; for (auto* nm : names) { UINT fmt = RegisterClipboardFormatW(nm); if (fmt) { DWORD zero = 0; put_hglobal(fmt, &zero, sizeof(zero)); } } }
    CloseClipboard(); if (out_seq) *out_seq = GetClipboardSequenceNumber(); if (!ok && error) *error = "写入剪贴板失败"; return ok;
}
uint32_t clipboard_sequence() { return GetClipboardSequenceNumber(); }
bool clipboard_sequence_is(uint32_t seq) { return GetClipboardSequenceNumber() == seq; }
void secure_clear_clipboard_snapshot(ClipSnapshot& snap) { for (auto& f : snap.formats) { if (!f.data.empty()) SecureZeroMemory(f.data.data(), f.data.size()); f.data.clear(); } snap.formats.clear(); snap.complete = false; }

// ---------------------------------------------------------------------------
// Foreground / target / paste
// ---------------------------------------------------------------------------
static std::wstring window_class_name(HWND hwnd) { wchar_t buf[256]{}; GetClassNameW(hwnd, buf, 255); return buf; }
bool is_own_window(void* hwnd_v) { HWND hwnd = (HWND)hwnd_v; if (!hwnd) return false; DWORD pid = 0; GetWindowThreadProcessId(hwnd, &pid); return pid == GetCurrentProcessId(); }
bool is_shell_window(void* hwnd_v) { HWND hwnd = (HWND)hwnd_v; if (!hwnd) return true; std::wstring c = window_class_name(hwnd); return c == L"Progman" || c == L"WorkerW" || c == L"Shell_TrayWnd" || c == L"Shell_SecondaryTrayWnd" || c == L"Windows.UI.Core.CoreWindow"; }
TargetInfo target_from_hwnd(void* hwnd_v) {
    TargetInfo t; HWND hwnd = (HWND)hwnd_v; if (!hwnd || !IsWindow(hwnd)) return t; t.hwnd = hwnd; DWORD pid = 0; DWORD tid = GetWindowThreadProcessId(hwnd, &pid); t.pid = pid; if (!pid || pid == GetCurrentProcessId()) return t;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); if (proc) { FILETIME ct{}, et{}, kt{}, ut{}; if (GetProcessTimes(proc, &ct, &et, &kt, &ut)) { ULARGE_INTEGER u; u.LowPart = ct.dwLowDateTime; u.HighPart = ct.dwHighDateTime; t.start_time = u.QuadPart; } wchar_t path[32768]; DWORD n = 32768; if (QueryFullProcessImageNameW(proc, 0, path, &n)) { std::wstring p(path, n); auto pos = p.find_last_of(L"\\/"); t.app_name = utf8_from_wide(pos == std::wstring::npos ? p : p.substr(pos + 1)); } CloseHandle(proc); }
    wchar_t title[1024]; int n = GetWindowTextW(hwnd, title, 1023); if (n > 0) t.window_title = utf8_from_wide(std::wstring(title, n));
    GUITHREADINFO gi{}; gi.cbSize = sizeof(gi); if (tid && GetGUIThreadInfo(tid, &gi)) t.focus_hwnd = gi.hwndFocus;
    t.valid = !t.app_name.empty() && !is_shell_window(hwnd); return t;
}
TargetInfo capture_foreground_target() { return target_from_hwnd(GetForegroundWindow()); }
bool same_target(const TargetInfo& a, const TargetInfo& b) { return a.valid && b.valid && a.hwnd == b.hwnd && a.pid == b.pid && a.start_time == b.start_time; }
static bool token_elevated(HANDLE proc) { HANDLE tok = nullptr; if (!proc || !OpenProcessToken(proc, TOKEN_QUERY, &tok)) return false; TOKEN_ELEVATION el{}; DWORD len = 0; bool out = false; if (GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &len)) out = el.TokenIsElevated != 0; CloseHandle(tok); return out; }
bool self_is_elevated() { HANDLE proc = GetCurrentProcess(); return token_elevated(proc); }
bool target_is_elevated(const TargetInfo& t) { if (!t.valid) return false; if (self_is_elevated()) return false; HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, t.pid); bool out = proc ? token_elevated(proc) : true; if (proc) CloseHandle(proc); return out; }
static ForegroundWatcher* g_fg_watcher = nullptr;
void CALLBACK ForegroundWatcher::win_event_proc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD) { if (g_fg_watcher) g_fg_watcher->on_foreground(hwnd); }
void ForegroundWatcher::on_foreground(void* hwnd) { if (!hwnd || is_own_window(hwnd) || is_shell_window(hwnd)) return; TargetInfo t = target_from_hwnd(hwnd); if (t.valid) { std::lock_guard<std::mutex> lk(mu_); last_ = t; } }
void ForegroundWatcher::start() {
    if (thread_.joinable()) return; stop_ = false; g_fg_watcher = this; TargetInfo cur = capture_foreground_target(); if (cur.valid) last_ = cur;
    thread_ = std::thread([this]() { thread_id_ = GetCurrentThreadId(); hook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, &ForegroundWatcher::win_event_proc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS); MSG msg; while (!stop_.load() && GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); } if (hook_) UnhookWinEvent((HWINEVENTHOOK)hook_); hook_ = nullptr; });
}
void ForegroundWatcher::stop() { stop_ = true; if (thread_id_) PostThreadMessageW(thread_id_, WM_QUIT, 0, 0); if (thread_.joinable()) thread_.join(); if (g_fg_watcher == this) g_fg_watcher = nullptr; }
ForegroundWatcher::~ForegroundWatcher() { stop(); }
TargetInfo ForegroundWatcher::last_external() { std::lock_guard<std::mutex> lk(mu_); return last_; }
bool wait_modifiers_released(int timeout_ms) {
    auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }; int elapsed = 0;
    while (elapsed <= timeout_ms) { if (!down(VK_CONTROL) && !down(VK_MENU) && !down(VK_SHIFT) && !down(VK_LWIN) && !down(VK_RWIN)) return true; Sleep(15); elapsed += 15; } return false;
}
bool send_ctrl_v(std::string* error) {
    INPUT in[4]{}; auto key = [](WORD vk, bool up) { INPUT i{}; i.type = INPUT_KEYBOARD; i.ki.wVk = vk; i.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0; return i; };
    in[0] = key(VK_CONTROL, false); in[1] = key('V', false); in[2] = key('V', true); in[3] = key(VK_CONTROL, true);
    UINT sent = SendInput(4, in, sizeof(INPUT)); if (sent != 4) { INPUT up[2] = {key('V', true), key(VK_CONTROL, true)}; SendInput(2, up, sizeof(INPUT)); if (error) *error = "SendInput 注入失败"; return false; } return true;
}

// ---------------------------------------------------------------------------
// autostart / shell
// ---------------------------------------------------------------------------
static const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"; static const wchar_t* RUN_VALUE = L"EchoWin32";
bool autostart_enabled() { HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return false; wchar_t buf[32768]; DWORD sz = sizeof(buf), type = 0; bool ok = RegQueryValueExW(k, RUN_VALUE, nullptr, &type, (LPBYTE)buf, &sz) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ); RegCloseKey(k); return ok; }
bool set_autostart(bool enable, std::string* error) {
    HKEY k; if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) { if (error) *error = "无法打开开机自启注册表项"; return false; }
    LSTATUS st; if (enable) { std::wstring v = L"\"" + exe_path() + L"\""; st = RegSetValueExW(k, RUN_VALUE, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t))); } else { st = RegDeleteValueW(k, RUN_VALUE); if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS; }
    RegCloseKey(k); if (st != ERROR_SUCCESS) { if (error) *error = "更新开机自启失败"; return false; } return true;
}
void play_feedback_sound(int kind) { const wchar_t* alias = kind == 0 ? L"SystemAsterisk" : (kind == 1 ? L"SystemExclamation" : L"SystemQuestion"); PlaySoundW(alias, nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT); }
void open_mic_privacy_settings() { ShellExecuteW(nullptr, L"open", L"ms-settings:privacy-microphone", nullptr, nullptr, SW_SHOWNORMAL); }
void open_folder(const std::filesystem::path& p) { ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
void open_text_file(const std::filesystem::path& p) { ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

} // namespace echo