#pragma once

#include <array>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace echo {

struct EchoError : std::runtime_error {
    std::string category;
    EchoError(std::string cat, const std::string& msg) : std::runtime_error(msg), category(std::move(cat)) {}
};

// ---------------------------------------------------------------------------
// util
// ---------------------------------------------------------------------------
std::string trim(std::string_view s);
std::string trim_right(std::string_view s);
std::string to_lower(std::string_view s);
bool iequals(std::string_view a, std::string_view b);
bool starts_with(std::string_view s, std::string_view p);
bool ends_with(std::string_view s, std::string_view p);
std::vector<std::string> split(std::string_view s, char sep, bool keep_empty = false);
std::string replace_all(std::string s, std::string_view from, std::string_view to);
std::string join(const std::vector<std::string>& v, std::string_view sep);
std::string utf8_from_wide(std::wstring_view w);
std::wstring wide_from_utf8(std::string_view s);
std::string base64_encode(const uint8_t* data, size_t len);
std::string base64_encode(std::string_view s);
std::string hex_encode(const uint8_t* data, size_t len);
std::string sha256_hex(std::string_view data);
std::string now_utc_iso8601();
int64_t now_unix_ms();
std::string new_uuid();
std::string url_encode(std::string_view s);
std::string redact_url(std::string_view url);
std::string sanitize_diagnostic(std::string_view text, const std::vector<std::string>& secrets = {});
std::string llm_error_summary(std::string_view text, const std::vector<std::string>& secrets = {});
size_t grapheme_count(std::string_view text);
std::string truncate_graphemes(std::string_view text, size_t max_chars);
std::string truncate_graphemes_suffix(std::string_view text, size_t max_chars);
bool is_valid_utf8(std::string_view s);
std::string read_file_text(const std::filesystem::path& p);
std::vector<uint8_t> read_file_bytes(const std::filesystem::path& p);
void write_file_bytes(const std::filesystem::path& p, const void* data, size_t len);

// ---------------------------------------------------------------------------
// config / vocabulary
// ---------------------------------------------------------------------------
enum class OutputMode { Polish, TranslateToEnglish };
std::string output_mode_str(OutputMode m);
std::optional<OutputMode> parse_output_mode(std::string_view s);

struct HotkeySpec { std::string key; std::vector<std::string> modifiers; };

struct AsrConfig {
    std::string provider = "dashscope-realtime";
    std::string endpoint = "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3-asr-flash-realtime";
    std::string model = "qwen3-asr-flash-realtime";
    std::string api_key;
    std::string api_key_env = "DASHSCOPE_API_KEY";
    double vad_threshold = 0.2;
    int vad_silence_ms = 800;
};

struct LlmConfig {
    bool enabled = true;
    std::string base_url = "https://ollama.com/v1";
    std::string model = "deepseek-v4.1-flash";
    std::map<std::string, std::string> headers;
    std::string api_key;
    std::string api_key_env = "OLLAMA_API_KEY";
    bool disable_thinking = true;
    std::string reasoning_effort = "none";
    double temperature = 0.1;
    double timeout_seconds = 120.0;
    int min_chars_to_polish = 4;
    int chunk_polish_threshold_chars = 1800;
    int chunk_target_chars = 850;
    int max_concurrent_chunks = 3;
    bool send_active_window_context = true;
};

struct Config {
    AsrConfig asr;
    LlmConfig llm;
    HotkeySpec hotkey{"e", {"win", "alt"}};
    std::optional<HotkeySpec> translate_hotkey = HotkeySpec{"e", {"win", "shift"}};
    std::string vocab_path;
    int history_limit = 1000;
    int keep_audio_recordings = 1000;
    int paste_restore_delay_ms = 300;
    std::string clipboard_restore_mode = "strict";
    bool fallback_to_raw_on_polish_error = true;
    bool interaction_sounds = false;
    bool mute_background_audio = true;
};

struct ConfigLoad { Config config; bool existed = false; std::string error; };
Config default_config();
Config parse_config_json(std::string_view json);
std::string config_to_json(const Config& c);
ConfigLoad load_config_file(const std::filesystem::path& p);
std::string resolved_api_key(const std::string& inline_key, const std::string& env_name,
                             const std::map<std::string, std::string>& env);
std::string default_config_json();
std::string starter_vocab_text();

struct DataPaths {
    std::filesystem::path root;
    std::filesystem::path config_file;
    std::filesystem::path vocab_file;
    std::filesystem::path history_file;
    std::filesystem::path history_lock;
    std::filesystem::path recordings_dir;
    std::filesystem::path pending_dir;
    std::filesystem::path logs_dir;
    std::filesystem::path state_dir;
    std::filesystem::path mute_journal;
};
DataPaths resolve_data_paths(const std::map<std::string, std::string>& env);
void ensure_data_dirs(const DataPaths& paths, const Config& cfg);

struct VocabMapping { std::string wrong; std::string right; };
struct Vocab { std::vector<std::string> terms; std::vector<VocabMapping> mappings; };
Vocab parse_vocab(std::string_view text);
std::string vocab_llm_section(const Vocab& v);
std::string vocab_corpus(const Vocab& v, size_t max_chars = 4000);

// ---------------------------------------------------------------------------
// prompt / chunking
// ---------------------------------------------------------------------------
std::string prompt_asset(std::string_view name);
std::string system_prompt(const Vocab& vocab, OutputMode mode);
std::string format_active_app_context(const std::optional<std::string>& app,
                                      const std::optional<std::string>& title,
                                      size_t max_title_chars = 80);
struct Seam { std::string kind; };
std::string user_prompt(const std::string& raw_transcript,
                        const std::optional<std::string>& active_app = std::nullopt,
                        const std::optional<std::string>& preceding_context = std::nullopt,
                        const std::optional<std::string>& recent_history = std::nullopt,
                        const std::string& leading_seam = "",
                        const std::string& trailing_seam = "",
                        OutputMode mode = OutputMode::Polish);
struct TranscriptChunk {
    std::string text;
    std::string preceding_context;
    std::string leading_seam;
    std::string trailing_seam;
    int index = 0;
};
std::vector<TranscriptChunk> split_transcript(const std::string& raw, int threshold_chars = 1800, int target_chars = 850);
std::string join_chunk_outputs(const std::vector<TranscriptChunk>& chunks, const std::vector<std::string>& outputs, OutputMode mode);

// ---------------------------------------------------------------------------
// protocol: SSE / ASR / LLM
// ---------------------------------------------------------------------------
struct SseLineBuffer {
    std::string pending;
    std::vector<std::string> append(const char* data, size_t len);
    std::optional<std::string> finish();
};
enum class SseKind { Delta, Done, Ignore };
struct SseEvent { SseKind kind = SseKind::Ignore; std::string content; };
SseEvent parse_sse_line(const std::string& line);
struct SseAccumulator {
    std::string content;
    bool done = false;
    bool finish_allowed = true;
    std::string error;
    bool failed = false;
    // returns false when the stream must stop (done or error)
    bool feed_line(const std::string& line);
    bool finish();
};
std::string extract_non_sse_content(const std::string& body);

constexpr size_t ASR_CHUNK_BYTES = 3200;
constexpr size_t ASR_TAIL_SILENCE_BYTES = 10240;
constexpr size_t ASR_MAX_OUTBOUND_BYTES = 320000;
std::string build_asr_session_update(const AsrConfig& cfg, const std::string& corpus_text);
std::string build_asr_audio_append(const uint8_t* pcm, size_t len);
std::string build_asr_session_finish();
struct TranscriptAccumulator {
    std::vector<std::string> completed;
    std::string current;
    std::string stash;
    bool protocol_warning = false;
    void apply_event_json(const std::string& json);
    void flush_partial_as_segment();
    std::string final_text() const;
    std::string live_text() const;
};

std::string validate_llm_base_url(const std::string& base_url);
std::string build_llm_request_body(const LlmConfig& cfg, const std::string& system, const std::string& user);
struct LlmResult { std::string content; std::string finish_reason; bool done = false; };

// ---------------------------------------------------------------------------
// storage: history / WAV / recovery
// ---------------------------------------------------------------------------
struct HistoryEntry {
    std::string id;
    std::string created_at;
    double duration_seconds = 0;
    std::string active_app;
    std::string raw_text;
    std::string polished_text;
    std::string translated_text;
    std::string audio_path;
    std::optional<int64_t> asr_latency_ms;
    std::optional<int64_t> polish_latency_ms;
    std::string status = "completed";
    std::string error_message;
    std::string asr_warning;
    std::string audio_warning;
    std::optional<bool> disable_recent_history;
    std::string output_mode;
    std::string app_name;
    std::string window_title;
    std::map<std::string, std::string> extra; // unknown keys -> raw JSON value
};
std::string history_entry_to_json(const HistoryEntry& e);
HistoryEntry history_entry_from_json(const std::string& json);
bool history_entry_is_clean(const HistoryEntry& e);
std::string history_preferred_text(const HistoryEntry& e, OutputMode mode);

class HistoryStore {
public:
    explicit HistoryStore(DataPaths paths) : paths_(std::move(paths)) {}
    std::vector<HistoryEntry> load() const;
    // Under cross-process lock: re-read disk, upsert by id, atomically replace file.
    std::vector<HistoryEntry> upsert(const HistoryEntry& entry);
    bool update(const std::string& id, const std::function<void(HistoryEntry&)>& fn);
    const DataPaths& paths() const { return paths_; }
private:
    DataPaths paths_;
};

void write_promotion_marker(const DataPaths& paths, const std::string& sid);
void clear_promotion_marker(const DataPaths& paths);
std::string read_promotion_marker(const DataPaths& paths);
void recover_promotions(const DataPaths& paths);
int cleanup_recordings(const DataPaths& paths, int keep);
void write_wav_header(uint8_t header[44], uint32_t data_bytes);
void write_wav_file_header(std::ostream& os, uint32_t data_bytes);
bool repair_wav_header(const std::filesystem::path& wav_path);
std::vector<uint8_t> make_wav_pcm16_silence(size_t samples);

// ---------------------------------------------------------------------------
// session state machine (pure)
// ---------------------------------------------------------------------------
enum class SessionState { Idle, Starting, Recording, Polishing };
struct SessionMachine {
    SessionState state = SessionState::Idle;
    uint64_t generation = 0;
    OutputMode mode = OutputMode::Polish;
    bool default_en = false;
    bool can_start(OutputMode requested, bool ready) const;
    bool begin_start(OutputMode requested);
    bool begin_recording();
    bool begin_polishing();
    bool finish();
    bool cancel();
    bool is_active() const { return state != SessionState::Idle; }
};

// ---------------------------------------------------------------------------
// waveform meter (pure): 20ms RMS window -> dBFS -> 15 bar targets (Rust-compatible)
// ---------------------------------------------------------------------------
struct WaveformMeter {
    static constexpr int kBarCount = 15;
    static constexpr size_t kSamplesPerWindow = 320;
    float smoothed_rms = 0.0f;
    std::array<float, kBarCount> bars{};
    std::vector<int16_t> pending;
    void reset();
    void push_samples(const int16_t* samples, size_t count);
    const std::array<float, kBarCount>& current() const { return bars; }
    float smoothed() const { return smoothed_rms; }
};

// ---------------------------------------------------------------------------
// scrolling waveform trace (pure): display amplitude history for the capsule.
// points[0] is oldest (left edge), points[kPoints-1] is newest (right edge).
// ---------------------------------------------------------------------------
struct WaveformTrace {
    static constexpr int kPoints = 48;
    std::array<float, kPoints> points{};
    void reset() { points.fill(0.0f); }
    void push(float linear); // linear 0..1 from WaveformMeter center bar (dBFS mapped)
};

} // namespace echo