#include "core/echo_core.h"
#include "yyjson.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>

namespace echo {

namespace {
struct YDoc { yyjson_doc* d = nullptr; ~YDoc() { if (d) yyjson_doc_free(d); } };
struct YMDoc { yyjson_mut_doc* d = yyjson_mut_doc_new(nullptr); ~YMDoc() { if (d) yyjson_mut_doc_free(d); } };
std::string mut_write(yyjson_mut_doc* d, yyjson_write_flag flags = 0) { size_t len = 0; char* s = yyjson_mut_write(d, flags, &len); if (!s) return {}; std::string out(s, len); free(s); return out; }
std::string jstr(const yyjson_val* o, const char* k) { const yyjson_val* v = yyjson_obj_get(o, k); return v && yyjson_is_str(v) ? std::string(yyjson_get_str(v), yyjson_get_len(v)) : std::string(); }
std::optional<std::string> jopt(const yyjson_val* o, const char* k) { const yyjson_val* v = yyjson_obj_get(o, k); if (!v || yyjson_is_null(v)) return std::nullopt; if (!yyjson_is_str(v)) return std::nullopt; return std::string(yyjson_get_str(v), yyjson_get_len(v)); }
const char* KNOWN[] = {"id","createdAt","durationSeconds","activeApp","rawText","polishedText","audioPath","asrLatencyMs","polishLatencyMs","status","errorMessage","asrWarning","audioWarning","disableRecentHistory","outputMode","appName","windowTitle"};
bool is_known(const std::string& k) { for (auto* x : KNOWN) if (k == x) return true; return false; }
struct FileLock {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit FileLock(const std::filesystem::path& p) {
        std::error_code ec; std::filesystem::create_directories(p.parent_path(), ec);
        h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) throw EchoError("io", "无法打开历史锁文件");
        OVERLAPPED ov{}; if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ov)) { CloseHandle(h); h = INVALID_HANDLE_VALUE; throw EchoError("io", "无法锁定历史文件"); }
    }
    ~FileLock() { if (h != INVALID_HANDLE_VALUE) { OVERLAPPED ov{}; UnlockFileEx(h, 0, 1, 0, &ov); CloseHandle(h); } }
};
std::string temp_suffix() { return "tmp." + std::to_string(GetCurrentProcessId()) + "." + new_uuid(); }
} // namespace

std::string history_entry_to_json(const HistoryEntry& e) {
    YMDoc md; yyjson_mut_doc* d = md.d; yyjson_mut_val* o = yyjson_mut_obj(d); yyjson_mut_doc_set_root(d, o);
    auto add_s = [&](const char* k, const std::string& v) { yyjson_mut_obj_add_strn(d, o, k, v.data(), v.size()); };
    add_s("id", e.id); add_s("createdAt", e.created_at); yyjson_mut_obj_add_real(d, o, "durationSeconds", e.duration_seconds);
    if (!e.active_app.empty()) add_s("activeApp", e.active_app); add_s("rawText", e.raw_text);
    if (!e.polished_text.empty()) add_s("polishedText", e.polished_text);
    if (!e.audio_path.empty()) add_s("audioPath", e.audio_path);
    if (e.asr_latency_ms) yyjson_mut_obj_add_int(d, o, "asrLatencyMs", *e.asr_latency_ms);
    if (e.polish_latency_ms) yyjson_mut_obj_add_int(d, o, "polishLatencyMs", *e.polish_latency_ms);
    add_s("status", e.status); if (!e.error_message.empty()) add_s("errorMessage", e.error_message);
    if (!e.asr_warning.empty()) add_s("asrWarning", e.asr_warning); if (!e.audio_warning.empty()) add_s("audioWarning", e.audio_warning);
    if (e.disable_recent_history) yyjson_mut_obj_add_bool(d, o, "disableRecentHistory", *e.disable_recent_history);
    if (!e.output_mode.empty()) add_s("outputMode", e.output_mode);
    if (!e.app_name.empty()) add_s("appName", e.app_name); if (!e.window_title.empty()) add_s("windowTitle", e.window_title);
    for (auto& kv : e.extra) { if (!kv.second.empty()) { yyjson_mut_val* raw = yyjson_mut_raw(d, kv.second.c_str()); if (raw) yyjson_mut_obj_add_val(d, o, kv.first.c_str(), raw); } }
    return mut_write(d);
}
HistoryEntry history_entry_from_json(const std::string& json) {
    YDoc doc; doc.d = yyjson_read(json.data(), json.size(), 0); if (!doc.d) throw EchoError("history", "历史记录不是合法 JSON");
    const yyjson_val* o = yyjson_doc_get_root(doc.d); if (!yyjson_is_obj(o)) throw EchoError("history", "历史记录必须为对象");
    HistoryEntry e; e.id = jstr(o, "id"); e.created_at = jstr(o, "createdAt"); e.duration_seconds = yyjson_get_num(yyjson_obj_get(o, "durationSeconds"));
    e.active_app = jstr(o, "activeApp"); e.raw_text = jstr(o, "rawText"); e.polished_text = jstr(o, "polishedText"); e.audio_path = jstr(o, "audioPath");
    if (const yyjson_val* v = yyjson_obj_get(o, "asrLatencyMs"); v && yyjson_is_num(v)) e.asr_latency_ms = (int64_t)yyjson_get_num(v);
    if (const yyjson_val* v = yyjson_obj_get(o, "polishLatencyMs"); v && yyjson_is_num(v)) e.polish_latency_ms = (int64_t)yyjson_get_num(v);
    e.status = jstr(o, "status"); e.error_message = jstr(o, "errorMessage"); e.asr_warning = jstr(o, "asrWarning"); e.audio_warning = jstr(o, "audioWarning");
    if (const yyjson_val* v = yyjson_obj_get(o, "disableRecentHistory"); v && yyjson_is_bool(v)) e.disable_recent_history = yyjson_get_bool(v);
    e.output_mode = jstr(o, "outputMode"); e.app_name = jstr(o, "appName"); e.window_title = jstr(o, "windowTitle");
    size_t idx, max; yyjson_val *k, *v; yyjson_obj_foreach(o, idx, max, k, v) { std::string key(yyjson_get_str(k), yyjson_get_len(k)); if (!is_known(key)) { size_t len = 0; char* s = yyjson_val_write(v, 0, &len); if (s) { e.extra[key] = std::string(s, len); free(s); } } }
    return e;
}
bool history_entry_is_clean(const HistoryEntry& e) { return e.status == "completed" && !trim(e.polished_text).empty() && e.asr_warning.empty() && e.audio_warning.empty() && e.error_message.empty(); }
std::string history_preferred_text(const HistoryEntry& e, OutputMode mode) {
    std::string want = output_mode_str(mode); bool same = e.output_mode.empty() ? mode == OutputMode::Polish : e.output_mode == want;
    if (same && !trim(e.polished_text).empty()) return e.polished_text; return e.raw_text;
}

std::vector<HistoryEntry> HistoryStore::load() const {
    std::vector<HistoryEntry> out; std::error_code ec; if (!std::filesystem::exists(paths_.history_file, ec)) return out;
    std::string text = read_file_text(paths_.history_file);
    for (auto& line : split(text, '\n')) { std::string t = trim(line); if (t.empty()) continue; out.push_back(history_entry_from_json(t)); }
    std::sort(out.begin(), out.end(), [](const HistoryEntry& a, const HistoryEntry& b) { return a.created_at > b.created_at; });
    return out;
}

static bool merge_entry(const HistoryEntry& current, const HistoryEntry& incoming, HistoryEntry& result) {
    // returns true when incoming should replace current
    bool current_unknown = !current.output_mode.empty() && current.output_mode != "polish" && current.output_mode != "translate_to_english";
    if (current_unknown) return false;
    std::string cur_mode = current.output_mode.empty() ? "polish" : current.output_mode;
    std::string in_mode = incoming.output_mode.empty() ? "polish" : incoming.output_mode;
    bool cur_success = current.status == "completed" && !trim(current.polished_text).empty();
    bool in_success = incoming.status == "completed" && !trim(incoming.polished_text).empty();
    if (cur_success && !(in_success && cur_mode == in_mode)) return false;
    if (cur_success && in_success && cur_mode == in_mode) { result = incoming; result.asr_warning = incoming.asr_warning.empty() ? current.asr_warning : incoming.asr_warning; result.audio_warning = incoming.audio_warning.empty() ? current.audio_warning : incoming.audio_warning; result.disable_recent_history = current.disable_recent_history || incoming.disable_recent_history; return true; }
    if (!in_success && cur_mode != in_mode && cur_success) return false;
    if (!in_success && !current.raw_text.empty() && current.status == "completed" && current.polished_text.empty() && in_mode != cur_mode) return false;
    result = incoming;
    if (current.disable_recent_history) result.disable_recent_history = true;
    return true;
}

static void write_history_atomic(const DataPaths& paths, const std::vector<HistoryEntry>& entries) {
    std::string text; for (auto& e : entries) { text += history_entry_to_json(e); text.push_back('\n'); }
    std::error_code ec; std::filesystem::create_directories(paths.history_file.parent_path(), ec);
    auto tmp = paths.history_file; tmp += "." + temp_suffix();
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); if (!f) throw EchoError("io", "无法写入历史临时文件"); f.write(text.data(), (std::streamsize)text.size()); f.flush(); if (!f) throw EchoError("io", "历史临时文件写入失败"); }
    if (!MoveFileExW(tmp.c_str(), paths.history_file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { std::error_code e2; std::filesystem::remove(tmp, e2); throw EchoError("io", "历史文件原子替换失败"); }
}

std::vector<HistoryEntry> HistoryStore::upsert(const HistoryEntry& entry) {
    FileLock lock(paths_.history_lock);
    std::vector<HistoryEntry> entries = load();
    bool found = false;
    for (auto& cur : entries) {
        if (cur.id != entry.id) continue; found = true; HistoryEntry merged; if (merge_entry(cur, entry, merged)) cur = merged; break;
    }
    if (!found) entries.insert(entries.begin(), entry);
    std::sort(entries.begin(), entries.end(), [](const HistoryEntry& a, const HistoryEntry& b) { return a.created_at > b.created_at; });
    write_history_atomic(paths_, entries);
    return entries;
}
bool HistoryStore::update(const std::string& id, const std::function<void(HistoryEntry&)>& fn) {
    FileLock lock(paths_.history_lock);
    auto entries = load(); bool found = false;
    for (auto& e : entries) { if (e.id == id) { HistoryEntry before = e; fn(e); HistoryEntry merged; if (merge_entry(before, e, merged)) e = merged; else e = before; found = true; break; } }
    if (!found) return false; write_history_atomic(paths_, entries); return true;
}

// ---- promotion marker / crash recovery / quota ----
static std::filesystem::path promotion_marker_path(const DataPaths& paths) { return paths.pending_dir / ".promoting"; }
void write_promotion_marker(const DataPaths& paths, const std::string& sid) {
    std::error_code ec; std::filesystem::create_directories(paths.pending_dir, ec);
    auto tmp = promotion_marker_path(paths); tmp += ".tmp";
    write_file_bytes(tmp, sid.data(), sid.size());
    MoveFileExW(tmp.c_str(), promotion_marker_path(paths).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
void clear_promotion_marker(const DataPaths& paths) { std::error_code ec; std::filesystem::remove(promotion_marker_path(paths), ec); }
std::string read_promotion_marker(const DataPaths& paths) {
    std::error_code ec; if (!std::filesystem::exists(promotion_marker_path(paths), ec)) return {};
    try { return trim(read_file_text(promotion_marker_path(paths))); } catch (...) { return {}; }
}
static bool safe_sid(const std::string& sid) { if (sid.empty() || sid.size() > 200) return false; for (unsigned char c : sid) { if (c == '/' || c == '\\' || c == ':' || c == 0 || c < 0x20) return false; } return sid != "." && sid != ".."; }
void recover_promotions(const DataPaths& paths) {
    std::string sid = read_promotion_marker(paths); if (sid.empty()) return; if (!safe_sid(sid)) { clear_promotion_marker(paths); return; }
    auto pending = paths.pending_dir / (sid + ".wav"); auto formal = paths.recordings_dir / (sid + ".wav");
    std::error_code ec; bool has_pending = std::filesystem::exists(pending, ec); bool has_formal = std::filesystem::exists(formal, ec);
    bool expect_formal = false;
    try { HistoryStore hs(paths); for (auto& e : hs.load()) { if (e.id != sid) continue; if (e.status == "completed" && !trim(e.polished_text).empty() && e.asr_warning.empty() && e.audio_warning.empty() && e.error_message.empty() && e.audio_path == "recordings/" + sid + ".wav") expect_formal = true; } } catch (...) {}
    if (expect_formal) { if (!has_formal && has_pending) { std::filesystem::create_directories(paths.recordings_dir, ec); std::filesystem::rename(pending, formal, ec); } else if (has_formal && has_pending) { std::filesystem::remove(pending, ec); } }
    else { if (has_formal && !has_pending) { std::filesystem::rename(formal, pending, ec); } else if (has_formal && has_pending) { std::filesystem::remove(formal, ec); } }
    clear_promotion_marker(paths);
}
int cleanup_recordings(const DataPaths& paths, int keep) {
    if (keep <= 0) return 0;
    struct Item { std::filesystem::path p; std::filesystem::file_time_type t; }; std::vector<Item> files; std::error_code ec;
    if (!std::filesystem::exists(paths.recordings_dir, ec)) return 0;
    for (auto& de : std::filesystem::directory_iterator(paths.recordings_dir, ec)) { if (!de.is_regular_file(ec)) continue; auto p = de.path(); if (p.extension() != L".wav") continue; std::filesystem::file_time_type t{}; std::error_code te; t = std::filesystem::last_write_time(p, te); if (te) continue; files.push_back({p, t}); }
    if ((int)files.size() <= keep) return 0;
    std::vector<std::string> protected_files;
    try { HistoryStore hs(paths); for (auto& e : hs.load()) { if (!e.audio_path.empty()) { auto pos = e.audio_path.find_last_of('/'); protected_files.push_back(pos == std::string::npos ? e.audio_path : e.audio_path.substr(pos + 1)); } } } catch (...) {}
    std::sort(files.begin(), files.end(), [](const Item& a, const Item& b) { return a.t < b.t; });
    int removed = 0; int total = (int)files.size();
    for (auto& f : files) { if (total <= keep) break; std::string name = utf8_from_wide(f.p.filename().wstring()); if (std::find(protected_files.begin(), protected_files.end(), name) != protected_files.end()) continue; if (std::filesystem::remove(f.p, ec)) { --total; ++removed; } }
    return removed;
}
void write_wav_header(uint8_t h[44], uint32_t data_bytes) {
    std::memset(h, 0, 44); std::memcpy(h, "RIFF", 4); uint32_t riff = 36 + data_bytes; std::memcpy(h + 4, &riff, 4); std::memcpy(h + 8, "WAVE", 4); std::memcpy(h + 12, "fmt ", 4);
    uint32_t fmt_size = 16; std::memcpy(h + 16, &fmt_size, 4); uint16_t fmt = 1, ch = 1, bits = 16, align = 2; uint32_t rate = 16000, byte_rate = 32000;
    std::memcpy(h + 20, &fmt, 2); std::memcpy(h + 22, &ch, 2); std::memcpy(h + 24, &rate, 4); std::memcpy(h + 28, &byte_rate, 4); std::memcpy(h + 32, &align, 2); std::memcpy(h + 34, &bits, 2);
    std::memcpy(h + 36, "data", 4); std::memcpy(h + 40, &data_bytes, 4);
}
void write_wav_file_header(std::ostream& os, uint32_t data_bytes) { uint8_t h[44]; write_wav_header(h, data_bytes); os.write((const char*)h, 44); }
bool repair_wav_header(const std::filesystem::path& p) {
    std::error_code ec; auto size = std::filesystem::file_size(p, ec); if (ec || size < 44) return false;
    uint32_t data = (uint32_t)(size - 44); uint8_t h[44]; write_wav_header(h, data);
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr); if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0; BOOL ok = WriteFile(f, h, 44, &written, nullptr); FlushFileBuffers(f); CloseHandle(f); return ok && written == 44;
}
std::vector<uint8_t> make_wav_pcm16_silence(size_t samples) { return std::vector<uint8_t>(samples * 2, 0); }

} // namespace echo