#pragma once
#include "core/echo_core.h"
#include <windows.h>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace echo {

std::map<std::string, std::string> get_process_env();
std::wstring exe_path();
std::wstring exe_dir();

class Logger {
public:
    void init(const std::filesystem::path& logs_dir);
    void event(const std::string& name, const std::map<std::string, std::string>& fields = {});
    void info(const std::string& text);
    void error(const std::string& text);
private:
    std::mutex mu_; std::filesystem::path dir_;
};

// ---- HTTP / WebSocket ----
struct UrlParts { std::string scheme, host, path; unsigned short port = 0; };
UrlParts parse_url(const std::string& url, bool websocket);
struct HttpResponse { int status = 0; std::string body; std::string content_type; };
HttpResponse http_post_json(const std::string& url, const std::map<std::string, std::string>& headers,
                            const std::string& body, int timeout_ms, std::atomic<bool>* cancel = nullptr);
// returns final HTTP status; on_bytes may return false to stop reading early.
int http_post_stream(const std::string& url, const std::map<std::string, std::string>& headers,
                     const std::string& body, int timeout_ms, std::atomic<bool>* cancel,
                     const std::function<bool(const char*, size_t)>& on_bytes, std::string* error);

class WinHttpWebSocket {
public:
    WinHttpWebSocket() = default;
    ~WinHttpWebSocket() { close(); }
    bool connect(const std::string& url, const std::map<std::string, std::string>& headers, std::string* error);
    bool send_text(const std::string& text, std::string* error);
    // returns 1 on message, 0 on closed, -1 on error
    int recv_text(std::string* out, std::string* error);
    void close();
    bool connected() const { return ws_ != nullptr; }
private:
    void* session_ = nullptr; void* connect_ = nullptr; void* request_ = nullptr; void* ws_ = nullptr;
    std::mutex mu_; std::atomic<bool> closing_{false};
};

// ---- WASAPI audio ----
struct AudioFormatInfo { unsigned sample_rate = 16000; unsigned channels = 1; unsigned bits = 16; };
class AudioCapture {
public:
    AudioCapture() = default; ~AudioCapture();
    // returns empty string on success, else error message
    std::string start(const std::function<void(const int16_t*, size_t)>& on_pcm);
    void stop();
    bool running() const { return running_.load(); }
    std::string error() const;
private:
    std::function<void(const int16_t*, size_t)> on_pcm_;
    std::atomic<bool> running_{false}; std::atomic<bool> stop_requested_{false};
    std::thread thread_; std::mutex err_mu_; std::string error_;
};

// ---- mute journal ----
bool mute_default_endpoint(const std::filesystem::path& journal, std::string* error);
bool restore_endpoint_mute(const std::filesystem::path& journal, std::string* error);
bool recover_endpoint_mute_on_startup(const std::filesystem::path& journal, std::string* error);

// ---- clipboard ----
struct ClipFormat { UINT format = 0; std::wstring name; std::vector<uint8_t> data; bool text_utf16 = false; };
struct ClipSnapshot { std::vector<ClipFormat> formats; uint32_t seq = 0; bool complete = true; std::string issue; };
ClipSnapshot snapshot_clipboard();
bool restore_clipboard(const ClipSnapshot& snap, std::string* error);
bool write_clipboard_text(const std::string& utf8_text, bool exclude_from_history, uint32_t* out_seq, std::string* error);
bool clipboard_sequence_is(uint32_t seq);
uint32_t clipboard_sequence();
void secure_clear_clipboard_snapshot(ClipSnapshot& snap);

// ---- foreground / paste ----
struct TargetInfo {
    void* hwnd = nullptr; unsigned long pid = 0; uint64_t start_time = 0; void* focus_hwnd = nullptr;
    std::string app_name; std::string window_title; bool valid = false;
};
TargetInfo capture_foreground_target();
TargetInfo target_from_hwnd(void* hwnd);
bool is_own_window(void* hwnd);
bool is_shell_window(void* hwnd);
bool same_target(const TargetInfo& a, const TargetInfo& b);
bool target_is_elevated(const TargetInfo& t);
bool self_is_elevated();
class ForegroundWatcher {
public:
    ForegroundWatcher() = default; ~ForegroundWatcher();
    void start(); void stop();
    TargetInfo last_external();
    static void CALLBACK win_event_proc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG id_object, LONG id_child, DWORD event_thread, DWORD time);
    void on_foreground(void* hwnd);
private:
    void* hook_ = nullptr; unsigned long thread_id_ = 0; std::thread thread_; std::atomic<bool> stop_{false};
    std::mutex mu_; TargetInfo last_;
};
bool wait_modifiers_released(int timeout_ms);
bool send_ctrl_v(std::string* error);

// ---- autostart / shell ----
bool autostart_enabled();
bool set_autostart(bool enable, std::string* error);
void play_feedback_sound(int kind);
void open_mic_privacy_settings();
void open_folder(const std::filesystem::path& p);
void open_text_file(const std::filesystem::path& p);

} // namespace echo