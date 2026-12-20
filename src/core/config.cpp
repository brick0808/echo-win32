#include "core/echo_core.h"
#include "yyjson.h"
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cstdlib>
#include <memory>
#include <cstring>

namespace echo {

namespace {
struct YDoc { yyjson_doc* d = nullptr; ~YDoc() { if (d) yyjson_doc_free(d); } };
struct YMDoc { yyjson_mut_doc* d = yyjson_mut_doc_new(nullptr); ~YMDoc() { if (d) yyjson_mut_doc_free(d); } };
std::string mut_write(yyjson_mut_doc* d, yyjson_write_flag flags = YYJSON_WRITE_PRETTY) {
    size_t len = 0; char* s = yyjson_mut_write(d, flags, &len); if (!s) return {};
    std::string out(s, len); free(s); return out;
}
const yyjson_val* need_obj(const yyjson_val* parent, const char* key) {
    const yyjson_val* v = yyjson_obj_get(parent, key); return v;
}
std::string get_str(const yyjson_val* obj, const char* key, const std::string& def) {
    const yyjson_val* v = yyjson_obj_get(obj, key); if (!v) return def;
    if (yyjson_is_null(v)) return def;
    if (!yyjson_is_str(v)) throw EchoError("config", std::string("配置字段类型错误: ") + key);
    return std::string(yyjson_get_str(v), yyjson_get_len(v));
}
bool get_bool(const yyjson_val* obj, const char* key, bool def) {
    const yyjson_val* v = yyjson_obj_get(obj, key); if (!v || yyjson_is_null(v)) return def;
    if (!yyjson_is_bool(v)) throw EchoError("config", std::string("配置字段类型错误: ") + key);
    return yyjson_get_bool(v);
}
double get_num(const yyjson_val* obj, const char* key, double def) {
    const yyjson_val* v = yyjson_obj_get(obj, key); if (!v || yyjson_is_null(v)) return def;
    if (!yyjson_is_num(v)) throw EchoError("config", std::string("配置字段类型错误: ") + key);
    return yyjson_get_num(v);
}
int get_int(const yyjson_val* obj, const char* key, int def) {
    double n = get_num(obj, key, (double)def); if (n < 0 || n > 1e9) throw EchoError("config", std::string("配置数值越界: ") + key);
    return (int)n;
}
HotkeySpec parse_hotkey(const yyjson_val* v, const char* name) {
    if (!yyjson_is_obj(v)) throw EchoError("config", std::string(name) + " 必须为对象");
    HotkeySpec h; h.key = to_lower(get_str(v, "key", ""));
    if (h.key.empty()) throw EchoError("config", std::string(name) + ".key 缺失");
    const yyjson_val* mods = yyjson_obj_get(v, "modifiers");
    if (!mods || !yyjson_is_arr(mods)) throw EchoError("config", std::string(name) + ".modifiers 必须为数组");
    for (size_t i = 0; i < yyjson_arr_size(mods); ++i) {
        const yyjson_val* m = yyjson_arr_get(mods, i); if (!yyjson_is_str(m)) throw EchoError("config", "modifiers 元素必须为字符串");
        h.modifiers.emplace_back(yyjson_get_str(m), yyjson_get_len(m));
    }
    if (h.modifiers.empty()) throw EchoError("config", std::string(name) + " 至少需要一个修饰键");
    return h;
}
const char* KNOWN_CONFIG_KEYS[] = {"asr","llm","hotkey","translateHotkey","vocabPath","historyLimit","keepAudioRecordings","pasteRestoreDelayMs","clipboardRestoreMode","fallbackToRawOnPolishError","interactionSounds","muteBackgroundAudio"};
} // namespace

Config default_config() {
    Config c; c.llm.headers = {{"User-Agent", "echo-win/{version}"}, {"x-opencode-session", "{sessionId}"}}; return c;
}

std::string config_to_json(const Config& c) {
    YMDoc md; yyjson_mut_doc* d = md.d; yyjson_mut_val* root = yyjson_mut_obj(d); yyjson_mut_doc_set_root(d, root);
    auto add_str = [&](yyjson_mut_val* o, const char* k, const std::string& v) { yyjson_mut_obj_add_strn(d, o, k, v.data(), v.size()); };
    auto add_bool = [&](yyjson_mut_val* o, const char* k, bool v) { yyjson_mut_obj_add_bool(d, o, k, v); };
    auto add_int = [&](yyjson_mut_val* o, const char* k, int v) { yyjson_mut_obj_add_int(d, o, k, v); };
    auto add_num = [&](yyjson_mut_val* o, const char* k, double v) { yyjson_mut_obj_add_real(d, o, k, v); };
    yyjson_mut_val* asr = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, root, "asr", asr);
    add_str(asr, "provider", c.asr.provider); add_str(asr, "endpoint", c.asr.endpoint); add_str(asr, "model", c.asr.model);
    add_str(asr, "apiKey", c.asr.api_key); add_str(asr, "apiKeyEnv", c.asr.api_key_env); add_num(asr, "vadThreshold", c.asr.vad_threshold); add_int(asr, "vadSilenceMs", c.asr.vad_silence_ms);
    yyjson_mut_val* llm = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, root, "llm", llm);
    add_bool(llm, "enabled", c.llm.enabled); add_str(llm, "baseUrl", c.llm.base_url); add_str(llm, "model", c.llm.model);
    yyjson_mut_val* hdr = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, llm, "headers", hdr); for (auto& kv : c.llm.headers) add_str(hdr, kv.first.c_str(), kv.second);
    add_str(llm, "apiKey", c.llm.api_key); add_str(llm, "apiKeyEnv", c.llm.api_key_env); add_bool(llm, "disableThinking", c.llm.disable_thinking);
    add_str(llm, "reasoningEffort", c.llm.reasoning_effort); add_num(llm, "temperature", c.llm.temperature); add_num(llm, "timeoutSeconds", c.llm.timeout_seconds);
    add_int(llm, "minCharsToPolish", c.llm.min_chars_to_polish); add_int(llm, "chunkPolishThresholdChars", c.llm.chunk_polish_threshold_chars);
    add_int(llm, "chunkTargetChars", c.llm.chunk_target_chars); add_int(llm, "maxConcurrentChunks", c.llm.max_concurrent_chunks); add_bool(llm, "sendActiveWindowContext", c.llm.send_active_window_context);
    auto add_hotkey = [&](const char* name, const HotkeySpec& h) {
        yyjson_mut_val* o = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, root, name, o); add_str(o, "key", h.key);
        yyjson_mut_val* arr = yyjson_mut_arr(d); yyjson_mut_obj_add_val(d, o, "modifiers", arr); for (auto& m : h.modifiers) yyjson_mut_arr_add_strn(d, arr, m.data(), m.size());
    };
    add_hotkey("hotkey", c.hotkey);
    if (c.translate_hotkey) add_hotkey("translateHotkey", *c.translate_hotkey); else yyjson_mut_obj_add_null(d, root, "translateHotkey");
    add_str(root, "vocabPath", c.vocab_path); add_int(root, "historyLimit", c.history_limit); add_int(root, "keepAudioRecordings", c.keep_audio_recordings);
    add_int(root, "pasteRestoreDelayMs", c.paste_restore_delay_ms); add_str(root, "clipboardRestoreMode", c.clipboard_restore_mode);
    add_bool(root, "fallbackToRawOnPolishError", c.fallback_to_raw_on_polish_error); add_bool(root, "interactionSounds", c.interaction_sounds); add_bool(root, "muteBackgroundAudio", c.mute_background_audio);
    return mut_write(d);
}
std::string default_config_json() { return config_to_json(default_config()); }

Config parse_config_json(std::string_view json) {
    Config c = default_config();
    YDoc doc; doc.d = yyjson_read(json.data(), json.size(), 0);
    if (!doc.d) throw EchoError("config", "config.json 不是合法 JSON");
    const yyjson_val* root = yyjson_doc_get_root(doc.d);
    if (!yyjson_is_obj(root)) throw EchoError("config", "config.json 顶层必须为对象");
    if (const yyjson_val* a = yyjson_obj_get(root, "asr")) {
        if (!yyjson_is_obj(a)) throw EchoError("config", "asr 必须为对象");
        c.asr.provider = get_str(a, "provider", c.asr.provider); c.asr.endpoint = get_str(a, "endpoint", c.asr.endpoint); c.asr.model = get_str(a, "model", c.asr.model);
        c.asr.api_key = get_str(a, "apiKey", c.asr.api_key); c.asr.api_key_env = get_str(a, "apiKeyEnv", c.asr.api_key_env);
        c.asr.vad_threshold = get_num(a, "vadThreshold", c.asr.vad_threshold); c.asr.vad_silence_ms = get_int(a, "vadSilenceMs", c.asr.vad_silence_ms);
    }
    if (const yyjson_val* l = yyjson_obj_get(root, "llm")) {
        if (!yyjson_is_obj(l)) throw EchoError("config", "llm 必须为对象");
        c.llm.enabled = get_bool(l, "enabled", c.llm.enabled); c.llm.base_url = get_str(l, "baseUrl", c.llm.base_url); c.llm.model = get_str(l, "model", c.llm.model);
        if (const yyjson_val* h = yyjson_obj_get(l, "headers")) {
            if (!yyjson_is_obj(h)) throw EchoError("config", "llm.headers 必须为对象");
            c.llm.headers.clear(); size_t idx, max; yyjson_val *k, *v; yyjson_obj_foreach(h, idx, max, k, v) { if (!yyjson_is_str(v)) throw EchoError("config", "llm.headers 值必须为字符串"); c.llm.headers[std::string(yyjson_get_str(k), yyjson_get_len(k))] = std::string(yyjson_get_str(v), yyjson_get_len(v)); }
        }
        c.llm.api_key = get_str(l, "apiKey", c.llm.api_key); c.llm.api_key_env = get_str(l, "apiKeyEnv", c.llm.api_key_env);
        c.llm.disable_thinking = get_bool(l, "disableThinking", c.llm.disable_thinking); c.llm.reasoning_effort = get_str(l, "reasoningEffort", c.llm.reasoning_effort);
        c.llm.temperature = get_num(l, "temperature", c.llm.temperature); c.llm.timeout_seconds = get_num(l, "timeoutSeconds", c.llm.timeout_seconds);
        c.llm.min_chars_to_polish = get_int(l, "minCharsToPolish", c.llm.min_chars_to_polish); c.llm.chunk_polish_threshold_chars = get_int(l, "chunkPolishThresholdChars", c.llm.chunk_polish_threshold_chars);
        c.llm.chunk_target_chars = get_int(l, "chunkTargetChars", c.llm.chunk_target_chars); c.llm.max_concurrent_chunks = get_int(l, "maxConcurrentChunks", c.llm.max_concurrent_chunks);
        c.llm.send_active_window_context = get_bool(l, "sendActiveWindowContext", c.llm.send_active_window_context);
    }
    if (const yyjson_val* h = yyjson_obj_get(root, "hotkey")) c.hotkey = parse_hotkey(h, "hotkey");
    if (const yyjson_val* t = yyjson_obj_get(root, "translateHotkey")) { if (yyjson_is_null(t)) c.translate_hotkey = std::nullopt; else c.translate_hotkey = parse_hotkey(t, "translateHotkey"); }
    c.vocab_path = get_str(root, "vocabPath", c.vocab_path); c.history_limit = get_int(root, "historyLimit", c.history_limit); c.keep_audio_recordings = get_int(root, "keepAudioRecordings", c.keep_audio_recordings);
    c.paste_restore_delay_ms = get_int(root, "pasteRestoreDelayMs", c.paste_restore_delay_ms); c.clipboard_restore_mode = get_str(root, "clipboardRestoreMode", c.clipboard_restore_mode);
    if (c.clipboard_restore_mode != "strict" && c.clipboard_restore_mode != "best_effort" && c.clipboard_restore_mode != "off") throw EchoError("config", "clipboardRestoreMode 非法");
    if (c.paste_restore_delay_ms < 80) c.paste_restore_delay_ms = 80;
    c.fallback_to_raw_on_polish_error = get_bool(root, "fallbackToRawOnPolishError", c.fallback_to_raw_on_polish_error);
    c.interaction_sounds = get_bool(root, "interactionSounds", c.interaction_sounds); c.mute_background_audio = get_bool(root, "muteBackgroundAudio", c.mute_background_audio);
    return c;
}

ConfigLoad load_config_file(const std::filesystem::path& p) {
    ConfigLoad out; out.config = default_config();
    std::error_code ec; if (!std::filesystem::exists(p, ec)) { out.existed = false; return out; }
    out.existed = true;
    try { out.config = parse_config_json(read_file_text(p)); } catch (const std::exception& e) { out.error = e.what(); }
    return out;
}
std::string resolved_api_key(const std::string& inline_key, const std::string& env_name, const std::map<std::string, std::string>& env) {
    if (!trim(inline_key).empty()) return inline_key;
    if (env_name.empty()) return {}; auto it = env.find(env_name); if (it != env.end()) return it->second; return {};
}

std::string starter_vocab_text() {
    return "# Echo 个人词表\n# 每行一个词条，或写 错词 -> 正确词（也支持 => 与 →）\n# 空行与 # / // 开头的行会被忽略。\n\nQwen3-ASR\n千问 -> Qwen\n";
}

DataPaths resolve_data_paths(const std::map<std::string, std::string>& env) {
    DataPaths p;
    auto it = env.find("ECHO_CONFIG_DIR"); std::filesystem::path root;
    if (it != env.end() && !trim(it->second).empty()) root = std::filesystem::path(wide_from_utf8(it->second));
    else {
        auto la = env.find("LOCALAPPDATA");
        if (la != env.end() && !la->second.empty()) root = std::filesystem::path(wide_from_utf8(la->second)) / L"Echo";
        else { PWSTR known = nullptr; if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known) { root = std::filesystem::path(known) / L"Echo"; CoTaskMemFree(known); } }
    }
    p.root = root; p.config_file = root / "config.json"; p.vocab_file = root / "vocab.txt";
    p.history_file = root / "history" / "entries.jsonl"; p.history_lock = root / "history" / "entries.jsonl.lock";
    p.recordings_dir = root / "recordings"; p.pending_dir = root / "recordings" / "pending"; p.logs_dir = root / "logs";
    p.state_dir = root / "state"; p.mute_journal = p.state_dir / "mute-journal.json";
    return p;
}
void ensure_data_dirs(const DataPaths& p, const Config& cfg) {
    std::error_code ec; std::filesystem::create_directories(p.pending_dir, ec); std::filesystem::create_directories(p.logs_dir, ec); std::filesystem::create_directories(p.state_dir, ec);
    if (!std::filesystem::exists(p.config_file, ec)) { try { std::string js = config_to_json(cfg); write_file_bytes(p.config_file, js.data(), js.size()); } catch (...) {} }
    if (!std::filesystem::exists(p.vocab_file, ec)) { auto v = starter_vocab_text(); try { write_file_bytes(p.vocab_file, v.data(), v.size()); } catch (...) {} }
}

Vocab parse_vocab(std::string_view text) {
    Vocab v; std::vector<std::string> seen_terms, seen_wrong;
    if (!is_valid_utf8(text)) return v;
    std::string s(text); if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s.erase(0, 3);
    for (auto raw_line : split(s, '\n')) {
        auto line = trim(raw_line); if (line.empty() || starts_with(line, "#") || starts_with(line, "//")) continue;
        size_t pos = std::string::npos; size_t arrow_len = 0;
        for (const char* arrow : {"->", "=>", "→"}) { auto f = line.find(arrow); if (f != std::string::npos && (pos == std::string::npos || f < pos)) { pos = f; arrow_len = strlen(arrow); } }
        if (pos != std::string::npos) {
            std::string wrong = trim(line.substr(0, pos)), right = trim(line.substr(pos + arrow_len)); if (wrong.empty() || right.empty()) continue;
            std::string lw = to_lower(wrong); if (std::find(seen_wrong.begin(), seen_wrong.end(), lw) == seen_wrong.end()) { seen_wrong.push_back(lw); v.mappings.push_back({wrong, right}); }
            std::string lr = to_lower(right); if (std::find(seen_terms.begin(), seen_terms.end(), lr) == seen_terms.end()) { seen_terms.push_back(lr); v.terms.push_back(right); }
        } else { std::string lt = to_lower(line); if (std::find(seen_terms.begin(), seen_terms.end(), lt) == seen_terms.end()) { seen_terms.push_back(lt); v.terms.push_back(line); } }
    }
    return v;
}
std::string vocab_llm_section(const Vocab& v) {
    if (v.terms.empty() && v.mappings.empty()) return {};
    std::vector<std::string> lines;
    if (!v.terms.empty()) lines.push_back(trim_right(prompt_asset("vocab_terms_prefix")) + join(v.terms, "、"));
    if (!v.mappings.empty()) { lines.push_back(trim_right(prompt_asset("vocab_mappings_header"))); for (auto& m : v.mappings) lines.push_back("- " + m.wrong + " -> " + m.right); }
    return join(lines, "\n");
}
std::string vocab_corpus(const Vocab& v, size_t max_chars) {
    std::string out; for (auto& t : v.terms) { std::string add = (out.empty() ? "" : ",") + t; if (grapheme_count(out + add) > max_chars) break; out += add; } return out;
}

} // namespace echo