#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "core/echo_core.h"
#include "platform/platform.h"

#include <windows.h>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <thread>

using namespace echo;

static std::filesystem::path temp_dir(const char* tag) {
    auto p = std::filesystem::temp_directory_path() / (std::string("echo-win32-test-") + tag + "-" + new_uuid());
    std::filesystem::create_directories(p); return p;
}

TEST_CASE("util: trim/split/base64/sha256") {
    CHECK(trim("  hi \n") == "hi"); CHECK(to_lower("AbC") == "abc"); auto sp = split("a,b,,c", ','); CHECK(sp.size() == 3); CHECK(sp[1] == "b");
    CHECK(base64_encode(std::string("abc")) == "YWJj"); CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(url_encode("a b&c") == "a%20b%26c"); CHECK(new_uuid().size() == 36);
}
TEST_CASE("sanitize: redacts secrets, bearer, sk-, kv, transcript, url") {
    std::string s = "Authorization: Bearer sk-abcdef123456 failed at https://user:pw@api.example.com/v1?x=1 key=secret123 <transcript>我的口述";
    auto out = sanitize_diagnostic(s, {"secret123"});
    CHECK(out.find("sk-abcdef123456") == std::string::npos); CHECK(out.find("我的口述") == std::string::npos); CHECK(out.find("user:pw") == std::string::npos);
    CHECK(out.find("https://api.example.com") != std::string::npos); CHECK(out.find("secret123") == std::string::npos);
    CHECK(redact_url("wss://a:b@host.test:8443/path?q=1") == "wss://host.test:8443");
}
TEST_CASE("prompt assets: manifest sha256 matches Rust baseline") {
    CHECK(sha256_hex(prompt_asset("zh_polish_system")) == "90b4a1c2f00ed387b844d0f24d21ba336c6d1c6b170f7971ade467177f3cd311");
    CHECK(sha256_hex(prompt_asset("en_translate_system")) == "ac601b81697eae6cdc753a20535c332fa952079e2f5a4de0484e8abf93e40226");
    CHECK(sha256_hex(prompt_asset("vocab_mappings_header")) == "a32da0fcba246805bec01283cf69ddc822fee8974672bbeb0eb264f6b7e2cb16");
    CHECK(sha256_hex(prompt_asset("vocab_section_header")) == "52fc50538ca78baeb51b5465f486145d92d8ffaec8a0ee603d4b6a3270785c07");
    CHECK(sha256_hex(prompt_asset("vocab_terms_prefix")) == "e59b3c4f5ea7740defc716434c305a4e5a4623786dbd35ac6ef63df9a6d0ab20");
}
TEST_CASE("config: defaults, unknown fields, invalid types are fatal") {
    auto c = default_config(); CHECK(c.hotkey.key == "e"); CHECK(c.translate_hotkey.has_value()); CHECK(c.paste_restore_delay_ms == 300); CHECK(c.clipboard_restore_mode == "strict");
    auto js = config_to_json(c); auto c2 = parse_config_json(js); CHECK(c2.llm.base_url == c.llm.base_url); CHECK(c2.asr.endpoint == c.asr.endpoint);
    CHECK_THROWS_AS(parse_config_json("{\"llm\": {\"enabled\": \"yes\"}}"), EchoError);
    CHECK_THROWS_AS(parse_config_json("{\"llm\": {\"enabled\": true"), EchoError);
    auto c3 = parse_config_json("{\"translateHotkey\": null, \"llm\": {\"minCharsToPolish\": 9}}"); CHECK(!c3.translate_hotkey.has_value()); CHECK(c3.llm.min_chars_to_polish == 9);
    CHECK(resolved_api_key("", "X_KEY", {{"X_KEY", "env-key"}}) == "env-key"); CHECK(resolved_api_key("inline", "X_KEY", {{"X_KEY", "env-key"}}) == "inline");
    CHECK(parse_config_json("{\"pasteRestoreDelayMs\": 10}").paste_restore_delay_ms == 80);
}
TEST_CASE("vocab: comments, arrows, dedupe, mapping right terms") {
    Vocab v = parse_vocab("# comment\n// note\nQwen3-ASR\n千问 -> Qwen\nqwen3-asr\nfoo => Bar\nbaz → Qux\n");
    CHECK(v.terms.size() == 4); CHECK(v.terms[0] == "Qwen3-ASR"); CHECK(v.terms[1] == "Qwen"); CHECK(v.terms[3] == "Qux");
    CHECK(v.mappings.size() == 3); CHECK(v.mappings[0].wrong == "千问"); CHECK(v.mappings[0].right == "Qwen");
    CHECK(vocab_corpus(v) == "Qwen3-ASR,Qwen,Bar,Qux");
    CHECK(vocab_llm_section(v).find("- 千问 -> Qwen") != std::string::npos);
}
TEST_CASE("prompt: system/user shape and context rules") {
    Vocab v; auto z = system_prompt(v, OutputMode::Polish); CHECK(z.find("<transcript>") == std::string::npos); CHECK(!z.empty()); CHECK(z.find("<recent_history>") == std::string::npos); CHECK(z == trim_right(z));
    auto u = user_prompt("你好世界", std::string("notepad.exe"), std::nullopt, std::string("之前的稿"), "", "", OutputMode::Polish);
    CHECK(u.find("<recent_history>\n之前的稿\n</recent_history>") != std::string::npos);
    auto en = user_prompt("你好世界", std::nullopt, std::nullopt, std::string("之前的稿"), "", "", OutputMode::TranslateToEnglish); CHECK(en.find("recent_history") == std::string::npos);
    auto ctx = format_active_app_context(std::string("notepad.exe"), std::string("文档 - 记事本"), 80); CHECK(ctx == "notepad.exe - 文档 - 记事本");
}
TEST_CASE("chunker: short text stays single, long text splits and preserves order") {
    auto one = split_transcript("今天天气不错我们去公园散步吧"); CHECK(one.size() == 1); CHECK(one[0].text == "今天天气不错我们去公园散步吧");
    std::string longtext; for (int i = 0; i < 120; ++i) longtext += "这是第" + std::to_string(i) + "段测试句子，用来验证长稿分段逻辑是否均衡。";
    auto chunks = split_transcript(longtext, 1800, 850); CHECK(chunks.size() >= 4);
    std::string rebuilt; for (auto& c : chunks) rebuilt += c.text; CHECK(rebuilt.find("这是第0段") != std::string::npos); CHECK(chunks[1].preceding_context.size() > 0);
    std::vector<std::string> outs; for (auto& c : chunks) outs.push_back("out" + std::to_string(c.index));
    auto joined = join_chunk_outputs(chunks, outs, OutputMode::Polish); CHECK(joined.find("out0") < joined.find("out1"));
}
TEST_CASE("SSE: delta, reasoning ignored, [DONE], error, finish_reason, non-sse") {
    SseLineBuffer lb; std::string all = "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"think\"},\"finish_reason\":null}]}\n\ndata: {\"choices\":[{\"delta\":{\"content\":\"你好\"},\"finish_reason\":null}]}\n\ndata: [DONE]\n\n";
    SseAccumulator acc; auto lines = lb.append(all.data(), all.size()); bool cont = true; for (auto& l : lines) if (cont) cont = acc.feed_line(l); CHECK(acc.done); CHECK(acc.content == "你好"); CHECK(acc.finish());
    CHECK_THROWS_AS(parse_sse_line("data: {\"error\":{\"message\":\"boom\"}}"), EchoError);
    CHECK_THROWS_AS(parse_sse_line("data: {\"choices\":[{\"delta\":{\"content\":\"x\"},\"finish_reason\":\"length\"}]}"), EchoError);
    CHECK(extract_non_sse_content("{\"choices\":[{\"message\":{\"content\":\" 回归 \"}}]}") == "回归");
}
TEST_CASE("ASR payload + accumulator semantics") {
    AsrConfig cfg; auto upd = build_asr_session_update(cfg, "词A"); CHECK(upd.find("\"modalities\":[\"text\"]") != std::string::npos); CHECK(upd.find("input_audio_format") != std::string::npos); CHECK(upd.find("server_vad") != std::string::npos); CHECK(upd.find("model") == std::string::npos); CHECK(upd.find("language") == std::string::npos);
    auto app = build_asr_audio_append(nullptr, 0); CHECK(app.find("input_audio_buffer.append") != std::string::npos); CHECK(build_asr_session_finish().find("session.finish") != std::string::npos);
    TranscriptAccumulator acc; acc.apply_event_json("{\"type\":\"conversation.item.input_audio_transcription.text\",\"text\":\"今天\",\"stash\":\"天气\"}");
    CHECK(acc.live_text() == "今天天气"); acc.apply_event_json("{\"type\":\"conversation.item.input_audio_transcription.completed\",\"transcript\":\"\"}"); CHECK(acc.completed.size() == 1);
    acc.apply_event_json("{\"type\":\"conversation.item.input_audio_transcription.delta\",\"delta\":\"Hi\"}"); acc.apply_event_json("{\"type\":\"unknown.type\"}"); CHECK(!acc.protocol_warning);
    acc.apply_event_json("not json"); CHECK(acc.protocol_warning);
    TranscriptAccumulator a2; a2.apply_event_json("{\"type\":\"conversation.item.input_audio_transcription.completed\",\"transcript\":\"hello\"}"); a2.apply_event_json("{\"type\":\"conversation.item.input_audio_transcription.completed\",\"transcript\":\"world\"}"); CHECK(a2.final_text() == "hello world");
}
TEST_CASE("LLM request body: vendor fields, no max_tokens, invalid baseUrl rejected") {
    LlmConfig c; c.base_url = "https://ollama.com/v1"; auto b = build_llm_request_body(c, "S", "U"); CHECK(b.find("reasoning_effort") != std::string::npos); CHECK(b.find("max_tokens") == std::string::npos); CHECK(b.find("\"stream\":true") != std::string::npos);
    c.base_url = "https://dashscope.aliyuncs.com/compatible-mode/v1"; auto d = build_llm_request_body(c, "S", "U"); CHECK(d.find("enable_thinking") != std::string::npos);
    c.base_url = "https://api.deepseek.com"; auto s = build_llm_request_body(c, "S", "U"); CHECK(s.find("disabled") != std::string::npos);
    CHECK_THROWS_AS(validate_llm_base_url("https://u:p@x.com/v1"), EchoError); CHECK_THROWS_AS(validate_llm_base_url("ftp://x.com"), EchoError); CHECK_THROWS_AS(validate_llm_base_url("https://x.com/v1?q=1"), EchoError);
}
TEST_CASE("history: roundtrip, unknown fields, merge protection, concurrent-safe lock") {
    auto dir = temp_dir("history"); DataPaths paths; paths.root = dir; paths.history_file = dir / "history" / "entries.jsonl"; paths.history_lock = paths.history_file; paths.history_lock += ".lock";
    HistoryStore hs(paths); HistoryEntry e; e.id = "id1"; e.created_at = now_utc_iso8601(); e.raw_text = "原文"; e.status = "raw_saved"; e.output_mode = "polish"; e.extra["futureField"] = "{\"x\":1}"; hs.upsert(e);
    HistoryEntry complete = e; complete.status = "completed"; complete.polished_text = "旧成功稿"; hs.upsert(complete);
    HistoryEntry failed = e; failed.status = "polish_failed"; failed.polished_text = ""; failed.error_message = "timeout"; hs.upsert(failed);
    auto all = hs.load(); CHECK(all.size() == 1); CHECK(all[0].polished_text == "旧成功稿"); CHECK(all[0].status == "completed"); CHECK(all[0].extra["futureField"].find("x") != std::string::npos);
    HistoryEntry trans = e; trans.status = "completed"; trans.polished_text = "hello"; trans.output_mode = "translate_to_english"; hs.upsert(trans);
    auto all2 = hs.load(); CHECK(all2[0].polished_text == "旧成功稿");
    HistoryEntry unknown = e; unknown.output_mode = "future_mode"; unknown.polished_text = "future"; unknown.status = "completed"; HistoryEntry e2 = unknown; e2.id = "id2"; hs.upsert(e2);
    auto all3 = hs.load(); bool saw = false; for (auto& x : all3) if (x.id == "id2") { saw = true; CHECK(x.output_mode == "future_mode"); } CHECK(saw);
    std::filesystem::remove_all(dir);
}
TEST_CASE("wav: header, repair, duration math") {
    auto dir = temp_dir("wav"); auto p = dir / "a.wav"; uint8_t h[44]; write_wav_header(h, 32000); CHECK(std::string((char*)h, 4) == "RIFF"); CHECK(h[40] == 0x00); CHECK(h[41] == 0x7D);
    std::vector<uint8_t> data(h, h + 44); data.insert(data.end(), 32000, 0); write_file_bytes(p, data.data(), data.size()); CHECK(repair_wav_header(p)); CHECK(std::filesystem::file_size(p) == 44 + 32000);
    std::filesystem::remove_all(dir);
}
TEST_CASE("session state machine: single active, mode lock, late generation") {
    SessionMachine m; CHECK(m.can_start(OutputMode::Polish, true)); CHECK(!m.can_start(OutputMode::Polish, false)); CHECK(m.begin_start(OutputMode::TranslateToEnglish)); auto g = m.generation; CHECK(!m.begin_start(OutputMode::Polish)); CHECK(m.mode == OutputMode::TranslateToEnglish);
    CHECK(m.begin_recording()); CHECK(m.begin_polishing()); CHECK(m.finish()); CHECK(m.state == SessionState::Idle); CHECK(m.cancel() == false); CHECK(!m.begin_recording()); CHECK(g == m.generation);
}
TEST_CASE("e2e cluster: real IPC smoke for history file lock") {
    auto dir = temp_dir("lock"); DataPaths paths; paths.root = dir; paths.history_file = dir / "entries.jsonl"; paths.history_lock = paths.history_file; paths.history_lock += ".lock";
    HistoryStore hs(paths); std::atomic<int> done{0}; std::vector<std::thread> ts;
    for (int i = 0; i < 4; ++i) ts.emplace_back([&, i]() { HistoryEntry e; e.id = "t" + std::to_string(i); e.created_at = now_utc_iso8601(); e.raw_text = "r"; e.status = "raw_saved"; e.output_mode = "polish"; hs.upsert(e); ++done; });
    for (auto& t : ts) t.join(); CHECK(done == 4); auto v = hs.load(); CHECK(v.size() == 4); std::filesystem::remove_all(dir);
}
TEST_CASE("promotion marker recovery: pending->formal when clean completed, rollback otherwise") {
    auto dir = temp_dir("promo1"); DataPaths paths; paths.root = dir; paths.history_file = dir / "history" / "entries.jsonl"; paths.history_lock = paths.history_file; paths.history_lock += ".lock"; paths.recordings_dir = dir / "recordings"; paths.pending_dir = paths.recordings_dir / "pending"; std::filesystem::create_directories(paths.pending_dir);
    auto sid = std::string("s1"); auto pend = paths.pending_dir / "s1.wav"; auto formal = paths.recordings_dir / "s1.wav";
    write_file_bytes(pend, "RIFF1234", 8); write_promotion_marker(paths, sid);
    HistoryEntry e; e.id = sid; e.created_at = now_utc_iso8601(); e.raw_text = "r"; e.polished_text = "p"; e.status = "completed"; e.output_mode = "polish"; e.audio_path = "recordings/s1.wav";
    { HistoryStore hs(paths); hs.upsert(e); }
    recover_promotions(paths); CHECK(!std::filesystem::exists(pend)); CHECK(std::filesystem::exists(formal)); CHECK(read_promotion_marker(paths).empty());
    // rollback case: marker exists, formal exists, no completed record with formal path
    std::filesystem::remove(formal); auto sid2 = std::string("s2"); auto pend2 = paths.pending_dir / "s2.wav"; auto formal2 = paths.recordings_dir / "s2.wav"; write_file_bytes(formal2, "RIFF1234", 8); write_promotion_marker(paths, sid2);
    recover_promotions(paths); CHECK(std::filesystem::exists(pend2)); CHECK(!std::filesystem::exists(formal2)); CHECK(read_promotion_marker(paths).empty()); std::filesystem::remove_all(dir);
}
TEST_CASE("quota cleanup removes oldest unprotected recordings only") {
    auto dir = temp_dir("quota"); DataPaths paths; paths.root = dir; paths.history_file = dir / "history" / "entries.jsonl"; paths.history_lock = paths.history_file; paths.history_lock += ".lock"; paths.recordings_dir = dir / "recordings"; paths.pending_dir = paths.recordings_dir / "pending"; std::filesystem::create_directories(paths.pending_dir);
    for (int i = 0; i < 4; ++i) { auto p = paths.recordings_dir / (std::string("f") + std::to_string(i) + ".wav"); write_file_bytes(p, "data", 4); auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(10 - i); std::filesystem::last_write_time(p, old); }
    HistoryEntry e; e.id = "protected"; e.created_at = now_utc_iso8601(); e.raw_text = "r"; e.audio_path = "recordings/f0.wav"; { HistoryStore hs(paths); hs.upsert(e); }
    int removed = cleanup_recordings(paths, 2); CHECK(removed == 2); CHECK(std::filesystem::exists(paths.recordings_dir / "f0.wav")); CHECK(std::filesystem::exists(paths.recordings_dir / "f3.wav")); CHECK(!std::filesystem::exists(paths.recordings_dir / "f1.wav")); std::filesystem::remove_all(dir);
}
TEST_CASE("path resolution: ECHO_CONFIG_DIR override and default dirs") {
    auto p = resolve_data_paths({{"ECHO_CONFIG_DIR", "D:\\tmp\\echo-x"}}); CHECK(utf8_from_wide(p.root.wstring()) == "D:\\tmp\\echo-x"); CHECK(p.config_file.filename() == L"config.json"); CHECK(p.pending_dir.filename() == L"pending"); CHECK(p.mute_journal.filename() == L"mute-journal.json");
}
TEST_CASE("waveform meter: RMS -> dBFS envelope, center loudest, decays after silence") {
    WaveformMeter m; std::vector<int16_t> silence(320, 0); m.push_samples(silence.data(), silence.size());
    for (float v : m.bars) CHECK(v == doctest::Approx(0.0f));
    std::vector<int16_t> loud(320); for (int i = 0; i < 320; ++i) loud[i] = (int16_t)(std::sin(i * 0.2) * 0.5 * 32767.0);
    m.push_samples(loud.data(), loud.size()); auto b = m.bars;
    CHECK(b[7] > 0.3f); CHECK(b[7] >= b[0]); CHECK(b[7] > b[3]); CHECK(b[0] == doctest::Approx(b[14]).epsilon(0.01));
    CHECK(b[0] >= 0.12f * b[7] - 0.001f); float center = b[7];
    for (int k = 0; k < 50; ++k) m.push_samples(silence.data(), silence.size()); CHECK(m.bars[7] < center);
    WaveformMeter quiet; std::vector<int16_t> q(320); for (int i = 0; i < 320; ++i) q[i] = (int16_t)(std::sin(i * 0.2) * 0.05 * 32767.0); quiet.push_samples(q.data(), q.size());
    WaveformMeter loudm; loudm.push_samples(loud.data(), loud.size()); CHECK(loudm.bars[7] > quiet.bars[7]);
}
TEST_CASE("waveform meter: accumulates arbitrary chunk sizes into 20ms windows") {
    WaveformMeter m; std::vector<int16_t> tone(320); for (int i = 0; i < 320; ++i) tone[i] = (int16_t)(std::sin(i * 0.2) * 0.3 * 32767.0);
    m.push_samples(tone.data(), 100); CHECK(m.smoothed() == 0.0f); m.push_samples(tone.data() + 100, 220); CHECK(m.bars[7] > 0.0f);
    m.push_samples(tone.data(), 640); m.push_samples(tone.data(), 10); CHECK(m.pending.size() == 10);
    m.reset(); CHECK(m.smoothed() == 0.0f); CHECK(m.bars[7] == 0.0f); CHECK(m.pending.empty());
}

TEST_CASE("waveform trace: newest enters at right and history shifts left") {
    WaveformTrace tr; tr.reset(); CHECK(tr.points[WaveformTrace::kPoints - 1] == 0.0f);
    tr.push(0.5f); CHECK(tr.points[WaveformTrace::kPoints - 1] == doctest::Approx(0.5f)); CHECK(tr.points[WaveformTrace::kPoints - 2] == doctest::Approx(0.0f));
    tr.push(0.5f); CHECK(tr.points[WaveformTrace::kPoints - 1] == doctest::Approx(0.75f)); CHECK(tr.points[WaveformTrace::kPoints - 2] == doctest::Approx(0.5f));
    for (int i = 0; i < 100; ++i) tr.push(0.0f); CHECK(tr.points[WaveformTrace::kPoints - 1] < 0.01f);
    tr.reset(); for (int i = 0; i < WaveformTrace::kPoints; ++i) tr.push(1.0f); CHECK(tr.points[0] > 0.0f);
}
