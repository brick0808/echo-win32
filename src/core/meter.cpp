#include "core/echo_core.h"
#include <algorithm>
#include <cmath>

namespace echo {

// Port of echo-win crates/echo-core/src/meter.rs WaveformMeter:
// - 20 ms (320 sample @16k) RMS window, exponential smoothing attack 0.55 / release 0.14
// - RMS -> dBFS (floor -60), map -48..-8 dBFS onto 0..1
// - symmetric center-weighted envelope, floor 0.12 at the edges
void WaveformMeter::reset() { smoothed_rms = 0.0f; bars.fill(0.0f); pending.clear(); }

void WaveformMeter::push_samples(const int16_t* samples, size_t count) {
    if (samples && count) pending.insert(pending.end(), samples, samples + count);
    size_t offset = 0;
    while (pending.size() - offset >= kSamplesPerWindow) {
        const int16_t* w = pending.data() + offset;
        double sum = 0.0;
        for (size_t i = 0; i < kSamplesPerWindow; ++i) { double v = w[i] / 32768.0; sum += v * v; }
        float r = (float)std::sqrt(sum / (double)kSamplesPerWindow);
        smoothed_rms = r > smoothed_rms ? smoothed_rms + (r - smoothed_rms) * 0.55f
                                         : smoothed_rms + (r - smoothed_rms) * 0.14f;
        float db = smoothed_rms <= 0.00001f ? -60.0f : 20.0f * std::log10(smoothed_rms);
        float linear = std::clamp((db + 48.0f) / 40.0f, 0.0f, 1.0f);
        const float center = (float)(kBarCount / 2);
        for (int i = 0; i < kBarCount; ++i) {
            float distance = std::fabs((float)i - center);
            float envelope = std::max(1.0f - distance / (center + 0.8f), 0.12f);
            bars[(size_t)i] = std::clamp(linear * envelope, 0.0f, 1.0f);
        }
        offset += kSamplesPerWindow;
    }
    if (offset) pending.erase(pending.begin(), pending.begin() + (std::ptrdiff_t)offset);
}

void WaveformTrace::push(float linear) {
    // 与 Rust capsule.rs::bar_level 相同的感知映射：×2.4 后开平方；再按 0.5 系数做显示平滑，
    // 让新采样从右端进入、全列向左移动一格时柱高变化不生硬。
    float target = std::sqrt(std::clamp(linear * 2.4f, 0.0f, 1.0f));
    float prev = points[kPoints - 1];
    float disp = std::clamp(prev + (target - prev) * 0.5f, 0.0f, 1.0f);
    for (int i = 0; i + 1 < kPoints; ++i) points[(size_t)i] = points[(size_t)i + 1];
    points[kPoints - 1] = disp;
}

} // namespace echo
