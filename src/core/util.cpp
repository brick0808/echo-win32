#include "core/echo_core.h"
#include "core/prompt_assets.h"

#include <windows.h>
#include <bcrypt.h>
#include <utf8proc.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <regex>
#include <sstream>

namespace echo {

std::string trim(std::string_view s) {
    size_t b = 0, e = s.size();
    auto is_ws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (b < e && is_ws((unsigned char)s[b])) ++b;
    while (e > b && is_ws((unsigned char)s[e - 1])) --e;
    return std::string(s.substr(b, e - b));
}
std::string trim_right(std::string_view s) {
    size_t e = s.size();
    auto is_ws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (e > 0 && is_ws((unsigned char)s[e - 1])) --e;
    return std::string(s.substr(0, e));
}
std::string to_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return out;
}
bool iequals(std::string_view a, std::string_view b) { return to_lower(a) == to_lower(b); }
bool starts_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
bool ends_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }

std::vector<std::string> split(std::string_view s, char sep, bool keep_empty) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == sep) {
            if (i > start || keep_empty) out.emplace_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}
std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) { s.replace(pos, from.size(), to); pos += to.size(); }
    return s;
}
std::string join(const std::vector<std::string>& v, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) { if (i) out += sep; out += v[i]; }
    return out;
}

std::string utf8_from_wide(std::wstring_view w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
    return out;
}
std::wstring wide_from_utf8(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string base64_encode(const uint8_t* data, size_t len) {
    std::string out; out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len) v |= (uint32_t)data[i + 2];
        out.push_back(B64[(v >> 18) & 63]); out.push_back(B64[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? B64[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < len ? B64[v & 63] : '=');
    }
    return out;
}
std::string base64_encode(std::string_view s) { return base64_encode((const uint8_t*)s.data(), s.size()); }
std::string hex_encode(const uint8_t* data, size_t len) {
    static const char H[] = "0123456789abcdef"; std::string out; out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) { out.push_back(H[data[i] >> 4]); out.push_back(H[data[i] & 15]); }
    return out;
}
std::string sha256_hex(std::string_view data) {
    unsigned char hash[32]{}; BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE h = nullptr; DWORD obj_len = 0, got = 0;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (st >= 0) st = BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof(obj_len), &got, 0);
    std::vector<unsigned char> obj(obj_len);
    if (st >= 0) st = BCryptCreateHash(alg, &h, obj.data(), obj_len, nullptr, 0, 0);
    if (st >= 0) st = BCryptHashData(h, (PUCHAR)data.data(), (ULONG)data.size(), 0);
    if (st >= 0) st = BCryptFinishHash(h, hash, sizeof(hash), 0);
    if (h) BCryptDestroyHash(h); if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (st < 0) throw EchoError("crypto", "SHA-256 计算失败");
    return hex_encode(hash, sizeof(hash));
}
std::string now_utc_iso8601() {
    SYSTEMTIME st; GetSystemTime(&st);
    char buf[32]; std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02uZ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}
int64_t now_unix_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}
std::string new_uuid() {
    unsigned char b[16]{};
    if (BCryptGenRandom(nullptr, b, sizeof(b), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        std::random_device rd; for (auto& x : b) x = (unsigned char)rd();
    }
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40); b[8] = (unsigned char)((b[8] & 0x3F) | 0x80);
    char buf[40]; std::snprintf(buf, sizeof(buf), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return buf;
}
std::string url_encode(std::string_view s) {
    static const char H[] = "0123456789ABCDEF"; std::string out;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out.push_back((char)c);
        else { out.push_back('%'); out.push_back(H[c >> 4]); out.push_back(H[c & 15]); }
    }
    return out;
}

std::string redact_url(std::string_view url) {
    std::string s(url);
    auto scheme = s.find("://");
    if (scheme == std::string::npos) return "<endpoint>";
    std::string out = s.substr(0, scheme + 3);
    size_t host_start = scheme + 3;
    size_t at = s.find('@', host_start);
    size_t host_end = s.find_first_of("/?#", host_start);
    if (at != std::string::npos && (host_end == std::string::npos || at < host_end)) host_start = at + 1;
    size_t end = host_end == std::string::npos ? s.size() : host_end;
    out += s.substr(host_start, end - host_start);
    return out;
}

std::string sanitize_diagnostic(std::string_view text, const std::vector<std::string>& secrets) {
    std::string s(text);
    for (const auto& sec : secrets) { if (!sec.empty()) s = replace_all(s, sec, "[redacted]"); }
    auto cut = s.find("<transcript>"); if (cut != std::string::npos) s = s.substr(0, cut) + "<transcript>[redacted]";
    static const std::regex bearer(R"((bearer\s+)[A-Za-z0-9._~+/=-]+)", std::regex::icase);
    s = std::regex_replace(s, bearer, "$1[redacted]");
    static const std::regex sk(R"(\bsk-[A-Za-z0-9_-]{6,}\b)");
    s = std::regex_replace(s, sk, "[redacted]");
    static const std::regex kv(R"(\b(api[_-]?key|token|password|authorization)\s*[:=]\s*[^\s,;"']+)", std::regex::icase);
    s = std::regex_replace(s, kv, "$1=[redacted]");
    static const std::regex url(R"(https?://[^\s\"'<>]+)");
    std::string out; size_t last = 0; std::smatch m;
    while (last < s.size() && std::regex_search(s.cbegin() + last, s.cend(), m, url)) {
        size_t pos = last + (size_t)m.position();
        out.append(s, last, pos - last); out += redact_url(m.str()); last = pos + (size_t)m.length();
    }
    out.append(s, last, std::string::npos);
    return out;
}
std::string llm_error_summary(std::string_view text, const std::vector<std::string>& secrets) {
    std::string s = sanitize_diagnostic(text, secrets);
    for (char& c : s) { if (c == '\n' || c == '\r' || c == '\t') c = ' '; }
    if (s.size() > 240) { s.resize(240); s += "…"; }
    return s;
}

size_t grapheme_count(std::string_view text) {
    size_t count = 0; utf8proc_int32_t state = 0; const utf8proc_uint8_t* p = (const utf8proc_uint8_t*)text.data();
    utf8proc_ssize_t len = (utf8proc_ssize_t)text.size();
    while (len > 0) {
        utf8proc_int32_t cp = 0; utf8proc_ssize_t n = utf8proc_iterate(p, len, &cp);
        if (n <= 0) { ++p; --len; ++count; continue; }
        int brk = utf8proc_grapheme_break_stateful(state, cp, &state);
        if (brk) ++count;
        p += n; len -= n;
    }
    return count;
}
std::string truncate_graphemes(std::string_view text, size_t max_chars) {
    if (grapheme_count(text) <= max_chars) return std::string(text);
    std::string out; utf8proc_int32_t state = 0; size_t count = 0;
    const utf8proc_uint8_t* p = (const utf8proc_uint8_t*)text.data(); utf8proc_ssize_t len = (utf8proc_ssize_t)text.size();
    while (len > 0 && count < max_chars) {
        utf8proc_int32_t cp = 0; utf8proc_ssize_t n = utf8proc_iterate(p, len, &cp);
        if (n <= 0) break;
        int brk = utf8proc_grapheme_break_stateful(state, cp, &state);
        if (brk && count == max_chars) break;
        out.append((const char*)p, (size_t)n);
        if (brk) ++count;
        p += n; len -= n;
    }
    return out;
}
std::string truncate_graphemes_suffix(std::string_view text, size_t max_chars) {
    if (grapheme_count(text) <= max_chars) return std::string(text);
    // collect grapheme boundaries
    std::vector<size_t> starts; utf8proc_int32_t state = 0;
    const utf8proc_uint8_t* p = (const utf8proc_uint8_t*)text.data(); utf8proc_ssize_t len = (utf8proc_ssize_t)text.size(); size_t off = 0;
    while (len > 0) {
        utf8proc_int32_t cp = 0; utf8proc_ssize_t n = utf8proc_iterate(p, len, &cp); if (n <= 0) break;
        int brk = utf8proc_grapheme_break_stateful(state, cp, &state);
        if (brk) starts.push_back(off);
        off += (size_t)n; p += n; len -= n;
    }
    if (starts.size() <= max_chars) return std::string(text);
    return std::string(text.substr(starts[starts.size() - max_chars]));
}
bool is_valid_utf8(std::string_view s) {
    const utf8proc_uint8_t* p = (const utf8proc_uint8_t*)s.data(); utf8proc_ssize_t len = (utf8proc_ssize_t)s.size();
    while (len > 0) { utf8proc_int32_t cp = 0; utf8proc_ssize_t n = utf8proc_iterate(p, len, &cp); if (n <= 0) return false; p += n; len -= n; }
    return true;
}
std::string read_file_text(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary); if (!f) throw EchoError("io", "无法读取文件: " + utf8_from_wide(p.wstring()));
    std::ostringstream ss; ss << f.rdbuf(); return ss.str();
}
std::vector<uint8_t> read_file_bytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary); if (!f) throw EchoError("io", "无法读取文件: " + utf8_from_wide(p.wstring()));
    f.seekg(0, std::ios::end); auto n = f.tellg(); f.seekg(0, std::ios::beg);
    std::vector<uint8_t> out((size_t)std::max<long long>(0, (long long)n)); if (!out.empty()) f.read((char*)out.data(), (std::streamsize)out.size());
    return out;
}
void write_file_bytes(const std::filesystem::path& p, const void* data, size_t len) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc); if (!f) throw EchoError("io", "无法写入文件: " + utf8_from_wide(p.wstring()));
    if (len) f.write((const char*)data, (std::streamsize)len); f.flush(); if (!f) throw EchoError("io", "写入失败: " + utf8_from_wide(p.wstring()));
}

std::string prompt_asset(std::string_view name) {
    if (name == "zh_polish_system") return std::string(PROMPT_ZH_POLISH_SYSTEM, PROMPT_ZH_POLISH_SYSTEM_LEN);
    if (name == "en_translate_system") return std::string(PROMPT_EN_TRANSLATE_SYSTEM, PROMPT_EN_TRANSLATE_SYSTEM_LEN);
    if (name == "vocab_section_header") return std::string(PROMPT_VOCAB_SECTION_HEADER, PROMPT_VOCAB_SECTION_HEADER_LEN);
    if (name == "vocab_terms_prefix") return std::string(PROMPT_VOCAB_TERMS_PREFIX, PROMPT_VOCAB_TERMS_PREFIX_LEN);
    if (name == "vocab_mappings_header") return std::string(PROMPT_VOCAB_MAPPINGS_HEADER, PROMPT_VOCAB_MAPPINGS_HEADER_LEN);
    return {};
}

} // namespace echo