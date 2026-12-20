#include "core/echo_core.h"
#include <utf8proc.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace echo {

static std::string strip_trailing_lf(std::string s) { if (!s.empty() && s.back() == '\n') s.pop_back(); return s; }
static std::string normalize_inline(const std::string& raw) {
    std::string out; bool last_space = true;
    for (unsigned char c : raw) {
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') { if (!last_space) { out.push_back(' '); last_space = true; } }
        else { out.push_back((char)c); last_space = false; }
    }
    return trim(out);
}
static std::string truncate_with_ellipsis(const std::string& text, size_t max_chars) {
    size_t limit = std::max<size_t>(max_chars, 8); if (grapheme_count(text) <= limit) return text;
    return trim(truncate_graphemes(text, limit - 1)) + "…";
}
std::string format_active_app_context(const std::optional<std::string>& app_opt, const std::optional<std::string>& title_opt, size_t max_title_chars) {
    std::string app = normalize_inline(app_opt.value_or("")); std::string title = normalize_inline(title_opt.value_or(""));
    if (app.empty()) return title.empty() ? std::string() : truncate_with_ellipsis(title, max_title_chars);
    if (title.empty() || iequals(title, app)) return app;
    return app + " - " + truncate_with_ellipsis(title, max_title_chars);
}
std::string system_prompt(const Vocab& vocab, OutputMode mode) {
    std::string rules = strip_trailing_lf(prompt_asset(mode == OutputMode::Polish ? "zh_polish_system" : "en_translate_system"));
    std::string section = vocab_llm_section(vocab);
    if (section.empty()) return rules;
    return rules + "\n\n" + strip_trailing_lf(prompt_asset("vocab_section_header")) + "\n" + section;
}
std::string user_prompt(const std::string& raw_transcript, const std::optional<std::string>& active_app, const std::optional<std::string>& preceding_context, const std::optional<std::string>& recent_history, const std::string& leading_seam, const std::string& trailing_seam, OutputMode mode) {
    bool translate = mode == OutputMode::TranslateToEnglish;
    std::vector<std::string> lines;
    if (active_app && !trim(*active_app).empty()) lines.push_back((translate ? "Active app context: " : "当前输入场景（前台应用）：") + trim(*active_app));
    if (preceding_context && !trim(*preceding_context).empty()) {
        lines.push_back(translate ? "Preceding Chinese transcript tail (<context> is read-only for continuity; do not translate or repeat it):" : "上文末尾（仅作上下文衔接参考，绝对不要重复输出 <context> 中的任何文字；若本段开头承接上文半句，请自然理顺句首，不要留下残缺主语或省略号）：");
        lines.push_back("<context>\n" + trim(*preceding_context) + "\n</context>");
    } else if (mode == OutputMode::Polish && recent_history && !trim(*recent_history).empty()) {
        lines.push_back("同一应用刚刚的口述记录（仅供短句同音错字纠偏与专词延续参考，绝对不要重复输出 <recent_history> 中的任何文字）：");
        lines.push_back("<recent_history>\n" + trim(*recent_history) + "\n</recent_history>");
    }
    if (!leading_seam.empty() || !trailing_seam.empty()) {
        lines.push_back(translate ? "If this chunk continues a numbered list from earlier, keep the original numbering; if unsure, prefer bullet points instead of restarting at 1." : "若原文延续上文的编号要点，请保留原有序号；无法确定是否承接上文编号时，优先使用无序要点，不要自行重新从 1 开始编号。");
        auto mid = [](const std::string& s) { return s == "hard_cut" || s == "mid_sentence" || s == "clause"; };
        if (mid(leading_seam) || mid(trailing_seam)) lines.push_back(translate ? "This chunk may have been split by length rather than a sentence boundary; preserve valid information at the edges and do not drop split half-sentences as disfluencies." : "本段首尾可能由程序按长度切分而非自然句末，请保留边界处的有效信息，不要把程序切分的半句当成口误残句删除。");
    }
    lines.push_back(translate ? "Translate the spoken transcript inside <transcript> into natural, native-sounding English. Output only the English text:" : "请整理以下 <transcript> 标签内的语音口述原文，只输出整理后的文本：");
    lines.push_back("<transcript>\n" + raw_transcript + "\n</transcript>");
    return join(lines, "\n");
}

// ---------------------------------------------------------------------------
// chunker: sentence/paragraph-aware greedy grouping; deterministic, grapheme-based.
// ---------------------------------------------------------------------------
static bool is_strong_end(std::string_view g) { return g == "。" || g == "！" || g == "？" || g == "!" || g == "?" || g == "；" || g == ";" || g == "\n" || g == "." && false; }
static bool is_weak_end(std::string_view g) { return g == "，" || g == "," || g == "、" || g == "：" || g == ":"; }
static std::vector<std::string> graphemes(const std::string& s) {
    std::vector<std::string> out; const utf8proc_uint8_t* p = (const utf8proc_uint8_t*)s.data(); utf8proc_ssize_t len = (utf8proc_ssize_t)s.size(); utf8proc_int32_t state = 0; size_t start = 0;
    while (len > 0) {
        utf8proc_int32_t cp = 0; utf8proc_ssize_t n = utf8proc_iterate(p, len, &cp); if (n <= 0) { ++p; --len; continue; }
        int brk = utf8proc_grapheme_break_stateful(state, cp, &state);
        if (brk && (size_t)(p - (const utf8proc_uint8_t*)s.data()) > start) { out.emplace_back(s.substr(start, (size_t)(p - (const utf8proc_uint8_t*)s.data()) - start)); start = (size_t)(p - (const utf8proc_uint8_t*)s.data()); }
        p += n; len -= n;
    }
    if (start < s.size()) out.emplace_back(s.substr(start));
    return out;
}
static std::string hard_cut_graphemes(const std::string& s, size_t max_chars) {
    if (grapheme_count(s) <= max_chars) return s;
    return truncate_graphemes(s, max_chars);
}
std::vector<TranscriptChunk> split_transcript(const std::string& raw, int threshold_chars, int target_chars) {
    std::string text = trim(raw);
    std::vector<TranscriptChunk> chunks;
    if (text.empty()) return chunks;
    if (threshold_chars <= 0) threshold_chars = 1800; if (target_chars <= 0) target_chars = 850;
    if ((int)grapheme_count(text) < threshold_chars) { TranscriptChunk c; c.text = text; c.index = 0; chunks.push_back(c); return chunks; }
    // units: paragraphs and sentence-terminated segments
    std::vector<std::string> units; std::string cur;
    for (auto& g : graphemes(text)) {
        cur += g;
        if (g == "\n") { units.push_back(cur); cur.clear(); }
        else if (is_strong_end(g)) { units.push_back(cur); cur.clear(); }
    }
    if (!cur.empty()) units.push_back(cur);
    // merge tiny units / hard cut oversized units
    std::vector<std::string> norm;
    for (auto& u : units) {
        std::string t = u;
        if ((int)grapheme_count(t) > target_chars * 2) {
            std::string rest = t;
            while ((int)grapheme_count(rest) > target_chars) { norm.push_back(truncate_graphemes(rest, (size_t)target_chars)); rest = rest.substr(truncate_graphemes(rest, (size_t)target_chars).size()); }
            if (!rest.empty()) norm.push_back(rest);
        } else if (!trim(t).empty()) norm.push_back(t);
    }
    std::string cur_chunk;
    auto flush = [&]() {
        std::string t = trim(cur_chunk); if (t.empty()) { cur_chunk.clear(); return; }
        TranscriptChunk c; c.text = t; c.index = (int)chunks.size(); chunks.push_back(c); cur_chunk.clear();
    };
    for (auto& u : norm) {
        int cu = (int)grapheme_count(cur_chunk), uu = (int)grapheme_count(u);
        if (!cur_chunk.empty() && cu + uu > target_chars) flush();
        cur_chunk += u;
    }
    flush();
    for (size_t i = 0; i < chunks.size(); ++i) {
        if (i > 0) { chunks[i].preceding_context = truncate_graphemes_suffix(chunks[i - 1].text, 130); chunks[i].leading_seam = chunks[i - 1].text.empty() ? "" : (ends_with(trim(chunks[i - 1].text), "\n") ? "paragraph" : (ends_with(chunks[i - 1].text, "。") || ends_with(chunks[i - 1].text, "！") || ends_with(chunks[i - 1].text, "？") || ends_with(chunks[i - 1].text, "!") || ends_with(chunks[i - 1].text, "?") ? "sentence" : "hard_cut")); }
        if (i + 1 < chunks.size()) { chunks[i].trailing_seam = chunks[i + 1].leading_seam; }
    }
    return chunks;
}
std::string join_chunk_outputs(const std::vector<TranscriptChunk>& chunks, const std::vector<std::string>& outputs, OutputMode mode) {
    std::string out;
    for (size_t i = 0; i < chunks.size() && i < outputs.size(); ++i) {
        std::string o = trim(outputs[i]); if (o.empty()) continue;
        if (!out.empty()) {
            bool hard = (chunks[i - 1].trailing_seam == "hard_cut" || chunks[i - 1].trailing_seam == "clause");
            if (hard) { if (mode == OutputMode::TranslateToEnglish) out += " "; }
            else out += "\n\n";
        }
        out += o;
    }
    return out;
}

} // namespace echo