#include "core/echo_core.h"

namespace echo {

std::string output_mode_str(OutputMode m) { return m == OutputMode::Polish ? "polish" : "translate_to_english"; }
std::optional<OutputMode> parse_output_mode(std::string_view s) {
    if (s == "polish") return OutputMode::Polish; if (s == "translate_to_english") return OutputMode::TranslateToEnglish; return std::nullopt;
}

bool SessionMachine::can_start(OutputMode requested, bool ready) const {
    (void)requested; return state == SessionState::Idle && ready;
}
bool SessionMachine::begin_start(OutputMode requested) {
    if (state != SessionState::Idle) return false; mode = requested; ++generation; state = SessionState::Starting; return true;
}
bool SessionMachine::begin_recording() { if (state != SessionState::Starting) return false; state = SessionState::Recording; return true; }
bool SessionMachine::begin_polishing() { if (state != SessionState::Recording) return false; state = SessionState::Polishing; return true; }
bool SessionMachine::finish() { if (state == SessionState::Idle) return false; state = SessionState::Idle; return true; }
bool SessionMachine::cancel() { if (state == SessionState::Idle) return false; state = SessionState::Idle; ++generation; return true; }

} // namespace echo
