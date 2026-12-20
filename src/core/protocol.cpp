#include "core/echo_core.h"
#include "yyjson.h"
#include <algorithm>
#include <cstring>
#include <memory>

namespace echo {

namespace {
struct YDoc { yyjson_doc* d = nullptr; ~YDoc() { if (d) yyjson_doc_free(d); } };
struct YMDoc { yyjson_mut_doc* d = yyjson_mut_doc_new(nullptr); ~YMDoc() { if (d) yyjson_mut_doc_free(d); } };
std::string mut_write(yyjson_mut_doc* d) { size_t len = 0; char* s = yyjson_mut_write(d, 0, &len); if (!s) return {}; std::string out(s, len); free(s); return out; }
std::string val_str(const yyjson_val* v) { return v && yyjson_is_str(v) ? std::string(yyjson_get_str(v), yyjson_get_len(v)) : std::string(); }
std::string join_asr_segments(const std::vector<std::string>& segs) {
    std::string result;
    for (auto& raw : segs) {
        std::string t = trim(raw); if (t.empty()) continue;
        if (!result.empty()) { unsigned char last = (unsigned char)result.back(); unsigned char first = (unsigned char)t.front(); if ((last >= 'A' && last <= 'Z') || (last >= 'a' && last <= 'z')) { if ((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z')) result.push_back(' '); } }
        result += t;
    }
    return result;
}
} // namespace

std::vector<std::string> SseLineBuffer::append(const char* data, size_t len) {
    std::vector<std::string> lines;
    for (size_t i = 0; i < len; ++i) {
        char c = data[i];
        if (c == '\n') { if (!pending.empty() && pending.back() == '\r') pending.pop_back(); lines.push_back(pending); pending.clear(); }
        else pending.push_back(c);
    }
    return lines;
}
std::optional<std::string> SseLineBuffer::finish() {
    if (pending.empty()) return std::nullopt; std::string l = pending; pending.clear(); if (!l.empty() && l.back() == '\r') l.pop_back(); return l;
}

SseEvent parse_sse_line(const std::string& line) {
    std::string trimmed = trim(line);
    if (!starts_with(trimmed, "data:")) return {};
    std::string payload = trim(trimmed.substr(5));
    if (payload.empty()) return {};
    if (payload == "[DONE]") return {SseKind::Done, {}};
    YDoc doc; doc.d = yyjson_read(payload.data(), payload.size(), 0);
    if (!doc.d) throw EchoError("llm", "模型返回了非法 SSE 数据");
    const yyjson_val* root = yyjson_doc_get_root(doc.d);
    if (!yyjson_is_obj(root)) throw EchoError("llm", "模型返回了空响应或非法 JSON");
    if (const yyjson_val* err = yyjson_obj_get(root, "error"); err && !yyjson_is_null(err)) {
        size_t len = 0; char* s = yyjson_val_write(err, 0, &len); std::string e = s ? std::string(s, len) : std::string("未知服务端错误"); if (s) free(s);
        throw EchoError("llm", "LLM 服务返回错误: " + llm_error_summary(e));
    }
    const yyjson_val* choices = yyjson_obj_get(root, "choices");
    if (!choices || !yyjson_is_arr(choices) || yyjson_arr_size(choices) == 0) return {};
    const yyjson_val* first = nullptr; size_t idx, max; yyjson_val* c;
    yyjson_arr_foreach(choices, idx, max, c) { if (!yyjson_is_obj(c)) return {}; if (idx == 0) first = c; }
    if (!first) return {};
    if (const yyjson_val* fr = yyjson_obj_get(first, "finish_reason"); fr && !yyjson_is_null(fr)) {
        if (!yyjson_is_str(fr)) throw EchoError("llm", "模型返回的 finish_reason 非法");
        std::string f = val_str(fr); if (!f.empty() && f != "stop") throw EchoError("llm", "模型输出不完整（finish_reason=" + f + "）");
    }
    const yyjson_val* delta = yyjson_obj_get(first, "delta");
    if (delta && yyjson_is_obj(delta)) { const yyjson_val* content = yyjson_obj_get(delta, "content"); if (content && yyjson_is_str(content)) return {SseKind::Delta, val_str(content)}; }
    const yyjson_val* message = yyjson_obj_get(first, "message");
    if (message && yyjson_is_obj(message)) { const yyjson_val* content = yyjson_obj_get(message, "content"); if (content && yyjson_is_str(content)) return {SseKind::Delta, val_str(content)}; }
    return {};
}

bool SseAccumulator::feed_line(const std::string& line) {
    if (done || failed) return false;
    try {
        SseEvent ev = parse_sse_line(line);
        if (ev.kind == SseKind::Delta) { content += ev.content; return true; }
        if (ev.kind == SseKind::Done) { done = true; return false; }
        return true;
    } catch (const std::exception& e) { failed = true; error = e.what(); return false; }
}
bool SseAccumulator::finish() {
    if (failed) return false;
    if (trim(content).empty()) { failed = true; error = "模型未返回有效文本"; return false; }
    done = true; return true;
}
std::string extract_non_sse_content(const std::string& body) {
    YDoc doc; doc.d = yyjson_read(body.data(), body.size(), 0); if (!doc.d) throw EchoError("llm", "LLM 返回了非法 JSON");
    const yyjson_val* root = yyjson_doc_get_root(doc.d); if (!yyjson_is_obj(root)) throw EchoError("llm", "LLM 返回格式错误");
    if (const yyjson_val* err = yyjson_obj_get(root, "error"); err && !yyjson_is_null(err)) throw EchoError("llm", "LLM 服务返回错误");
    const yyjson_val* choices = yyjson_obj_get(root, "choices"); if (!choices || !yyjson_is_arr(choices) || yyjson_arr_size(choices) == 0) throw EchoError("llm", "模型未返回有效文本");
    const yyjson_val* first = yyjson_arr_get(choices, 0); if (!first || !yyjson_is_obj(first)) throw EchoError("llm", "模型返回格式错误");
    if (const yyjson_val* fr = yyjson_obj_get(first, "finish_reason"); fr && !yyjson_is_null(fr)) { std::string f = val_str(fr); if (!f.empty() && f != "stop") throw EchoError("llm", "模型输出不完整（finish_reason=" + f + "）"); }
    const yyjson_val* msg = yyjson_obj_get(first, "message"); if (!msg || !yyjson_is_obj(msg)) throw EchoError("llm", "模型未返回有效文本");
    std::string content = trim(val_str(yyjson_obj_get(msg, "content"))); if (content.empty()) throw EchoError("llm", "模型未返回有效文本");
    return content;
}

std::string build_asr_session_update(const AsrConfig& cfg, const std::string& corpus_text) {
    YMDoc md; yyjson_mut_doc* d = md.d; yyjson_mut_val* root = yyjson_mut_obj(d); yyjson_mut_doc_set_root(d, root);
    std::string ev = "evt_" + new_uuid(); yyjson_mut_obj_add_strn(d, root, "event_id", ev.data(), ev.size()); yyjson_mut_obj_add_str(d, root, "type", "session.update");
    yyjson_mut_val* session = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, root, "session", session);
    yyjson_mut_val* mods = yyjson_mut_arr(d); yyjson_mut_arr_add_str(d, mods, "text"); yyjson_mut_obj_add_val(d, session, "modalities", mods);
    yyjson_mut_obj_add_str(d, session, "input_audio_format", "pcm"); yyjson_mut_obj_add_int(d, session, "sample_rate", 16000);
    yyjson_mut_val* td = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, session, "turn_detection", td); yyjson_mut_obj_add_str(d, td, "type", "server_vad"); yyjson_mut_obj_add_real(d, td, "threshold", cfg.vad_threshold); yyjson_mut_obj_add_int(d, td, "silence_duration_ms", cfg.vad_silence_ms);
    std::string clean = trim(corpus_text);
    if (!clean.empty()) { yyjson_mut_val* iat = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, session, "input_audio_transcription", iat); yyjson_mut_val* corpus = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, iat, "corpus", corpus); yyjson_mut_obj_add_strn(d, corpus, "text", clean.data(), clean.size()); }
    return mut_write(d);
}
std::string build_asr_audio_append(const uint8_t* pcm, size_t len) {
    YMDoc md; yyjson_mut_doc* d = md.d; yyjson_mut_val* root = yyjson_mut_obj(d); yyjson_mut_doc_set_root(d, root);
    std::string ev = "evt_" + new_uuid(); std::string audio = base64_encode(pcm, len);
    yyjson_mut_obj_add_strn(d, root, "event_id", ev.data(), ev.size()); yyjson_mut_obj_add_str(d, root, "type", "input_audio_buffer.append"); yyjson_mut_obj_add_strn(d, root, "audio", audio.data(), audio.size());
    return mut_write(d);
}
std::string build_asr_session_finish() {
    YMDoc md; yyjson_mut_doc* d = md.d; yyjson_mut_val* root = yyjson_mut_obj(d); yyjson_mut_doc_set_root(d, root);
    std::string ev = "evt_" + new_uuid(); yyjson_mut_obj_add_strn(d, root, "event_id", ev.data(), ev.size()); yyjson_mut_obj_add_str(d, root, "type", "session.finish");
    return mut_write(d);
}

void TranscriptAccumulator::flush_partial_as_segment() {
    std::string combined = trim(current + stash); if (!combined.empty()) completed.push_back(combined); current.clear(); stash.clear();
}
void TranscriptAccumulator::apply_event_json(const std::string& json) {
    YDoc doc; doc.d = yyjson_read(json.data(), json.size(), 0);
    if (!doc.d) { protocol_warning = true; return; }
    const yyjson_val* root = yyjson_doc_get_root(doc.d); if (!yyjson_is_obj(root)) { protocol_warning = true; return; }
    const yyjson_val* tv = yyjson_obj_get(root, "type"); if (!tv || !yyjson_is_str(tv)) { protocol_warning = true; return; }
    std::string type = val_str(tv); if (trim(type).empty()) { protocol_warning = true; return; }
    if (type == "conversation.item.input_audio_transcription.text") {
        const yyjson_val* text = yyjson_obj_get(root, "text"); if (!text || !yyjson_is_str(text)) { protocol_warning = true; return; }
        const yyjson_val* st = yyjson_obj_get(root, "stash"); if (st && !yyjson_is_null(st) && !yyjson_is_str(st)) { protocol_warning = true; return; }
        current = val_str(text); stash = st && yyjson_is_str(st) ? val_str(st) : std::string();
    } else if (type == "conversation.item.input_audio_transcription.delta") {
        const yyjson_val* delta = yyjson_obj_get(root, "delta"); if (!delta || !yyjson_is_str(delta)) { protocol_warning = true; return; } current += val_str(delta);
    } else if (type == "conversation.item.input_audio_transcription.completed") {
        const yyjson_val* tr = yyjson_obj_get(root, "transcript"); if (!tr || !yyjson_is_str(tr)) { protocol_warning = true; return; }
        std::string clean = trim(val_str(tr)); if (clean.empty()) flush_partial_as_segment(); else { completed.push_back(clean); current.clear(); stash.clear(); }
    } else if (type == "conversation.item.input_audio_transcription.failed" || type == "error") {
        protocol_warning = true;
    }
}
std::string TranscriptAccumulator::final_text() const { std::vector<std::string> segs = completed; std::string tail = trim(current + stash); if (!tail.empty()) segs.push_back(tail); return join_asr_segments(segs); }
std::string TranscriptAccumulator::live_text() const { return final_text(); }

std::string validate_llm_base_url(const std::string& base_url) {
    std::string s = trim(base_url); while (!s.empty() && s.back() == '/') s.pop_back();
    auto scheme_pos = s.find("://"); if (scheme_pos == std::string::npos) throw EchoError("llm", "LLM baseUrl 非法");
    std::string scheme = to_lower(s.substr(0, scheme_pos)); if (scheme != "http" && scheme != "https") throw EchoError("llm", "LLM baseUrl 仅支持 http/https");
    std::string rest = s.substr(scheme_pos + 3); if (rest.empty() || rest.find('?') != std::string::npos || rest.find('#') != std::string::npos || rest.find('@') != std::string::npos) throw EchoError("llm", "LLM baseUrl 非法或包含凭据/查询串");
    size_t slash = rest.find('/'); std::string host = rest.substr(0, slash); if (host.empty() || host.find(' ') != std::string::npos) throw EchoError("llm", "LLM baseUrl 缺少主机名");
    return s;
}

std::string build_llm_request_body(const LlmConfig& cfg, const std::string& system, const std::string& user) {
    std::string base = to_lower(validate_llm_base_url(cfg.base_url));
    YMDoc md; yyjson_mut_doc* d = md.d; yyjson_mut_val* root = yyjson_mut_obj(d); yyjson_mut_doc_set_root(d, root);
    yyjson_mut_obj_add_strn(d, root, "model", cfg.model.data(), cfg.model.size());
    yyjson_mut_val* msgs = yyjson_mut_arr(d); yyjson_mut_obj_add_val(d, root, "messages", msgs);
    yyjson_mut_val* m1 = yyjson_mut_obj(d); yyjson_mut_arr_add_val(msgs, m1); yyjson_mut_obj_add_str(d, m1, "role", "system"); yyjson_mut_obj_add_strn(d, m1, "content", system.data(), system.size());
    yyjson_mut_val* m2 = yyjson_mut_obj(d); yyjson_mut_arr_add_val(msgs, m2); yyjson_mut_obj_add_str(d, m2, "role", "user"); yyjson_mut_obj_add_strn(d, m2, "content", user.data(), user.size());
    yyjson_mut_obj_add_real(d, root, "temperature", cfg.temperature); yyjson_mut_obj_add_bool(d, root, "stream", true);
    std::string effort = to_lower(trim(cfg.reasoning_effort));
    auto add_str = [&](const char* k, const std::string& v) { yyjson_mut_obj_add_strn(d, root, k, v.data(), v.size()); };
    if (base.find("ollama.com") != std::string::npos || base.find("localhost") != std::string::npos || base.find("127.0.0.1") != std::string::npos) {
        if (!effort.empty()) add_str("reasoning_effort", effort); else if (cfg.disable_thinking) add_str("reasoning_effort", "none");
    } else if (base.find("dashscope") != std::string::npos) {
        if (effort == "none" || (effort.empty() && cfg.disable_thinking)) yyjson_mut_obj_add_bool(d, root, "enable_thinking", false);
        else if (!effort.empty()) { yyjson_mut_obj_add_bool(d, root, "enable_thinking", true); add_str("reasoning_effort", effort); }
    } else if (base.find("deepseek.com") != std::string::npos) {
        if (effort == "none" || (effort.empty() && cfg.disable_thinking)) { yyjson_mut_val* t = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, root, "thinking", t); yyjson_mut_obj_add_str(d, t, "type", "disabled"); add_str("reasoning_effort", "none"); }
        else if (!effort.empty()) { yyjson_mut_val* t = yyjson_mut_obj(d); yyjson_mut_obj_add_val(d, root, "thinking", t); yyjson_mut_obj_add_str(d, t, "type", "enabled"); add_str("reasoning_effort", effort); }
    } else if (!effort.empty()) add_str("reasoning_effort", effort);
    return mut_write(d);
}

} // namespace echo