#pragma once

#include <dsp_core/AudioBlock.h>

#include <cmath>
#include <cstdint>

namespace stem_editor {

// Analysis helpers for the DSP verification invariants (NaN/Inf, level, DC, clicks).

[[nodiscard]] inline std::int64_t countNonFinite(const AudioView& audio) noexcept {
    std::int64_t count = 0;
    for (int c = 0; c < audio.numChannels; ++c) {
        const float* data = audio.channels[c];
        for (std::int64_t i = 0; i < audio.numSamples; ++i) {
            if (!std::isfinite(data[i])) {
                ++count;
            }
        }
    }
    return count;
}

[[nodiscard]] inline std::int64_t countNonFinite(const AudioBuffer& audio) noexcept {
    return countNonFinite(audio.view());
}

// Replaces every NaN/Inf with zero so a misbehaving model cannot poison the splice. Returns the
// number of samples it repaired.
inline std::int64_t sanitizeNonFinite(AudioBuffer& audio) noexcept {
    std::int64_t repaired = 0;
    for (int c = 0; c < audio.numChannels(); ++c) {
        float* data = audio.channelData(c);
        for (std::int64_t i = 0; i < audio.numSamples(); ++i) {
            if (!std::isfinite(data[i])) {
                data[i] = 0.0f;
                ++repaired;
            }
        }
    }
    return repaired;
}

[[nodiscard]] inline float peak(const AudioView& audio) noexcept {
    float maxAbs = 0.0f;
    for (int c = 0; c < audio.numChannels; ++c) {
        const float* data = audio.channels[c];
        for (std::int64_t i = 0; i < audio.numSamples; ++i) {
            maxAbs = std::max(maxAbs, std::abs(data[i]));
        }
    }
    return maxAbs;
}

// Mean of every sample across every channel; a healthy musical signal sits well under 1e-4.
[[nodiscard]] inline double dcOffset(const AudioView& audio) noexcept {
    const auto total = static_cast<std::int64_t>(audio.numChannels) * audio.numSamples;
    if (total <= 0) {
        return 0.0;
    }

    double sum = 0.0;
    for (int c = 0; c < audio.numChannels; ++c) {
        const float* data = audio.channels[c];
        for (std::int64_t i = 0; i < audio.numSamples; ++i) {
            sum += static_cast<double>(data[i]);
        }
    }
    return sum / static_cast<double>(total);
}

[[nodiscard]] inline double rms(const AudioView& audio) noexcept {
    const auto total = static_cast<std::int64_t>(audio.numChannels) * audio.numSamples;
    if (total <= 0) {
        return 0.0;
    }

    double sum = 0.0;
    for (int c = 0; c < audio.numChannels; ++c) {
        const float* data = audio.channels[c];
        for (std::int64_t i = 0; i < audio.numSamples; ++i) {
            sum += static_cast<double>(data[i]) * static_cast<double>(data[i]);
        }
    }
    return std::sqrt(sum / static_cast<double>(total));
}

// Largest sample-to-sample step: a splice that clicks shows up here.
[[nodiscard]] inline float maxStepDelta(const AudioView& audio) noexcept {
    float delta = 0.0f;
    for (int c = 0; c < audio.numChannels; ++c) {
        const float* data = audio.channels[c];
        for (std::int64_t i = 1; i < audio.numSamples; ++i) {
            delta = std::max(delta, std::abs(data[i] - data[i - 1]));
        }
    }
    return delta;
}

} // namespace stem_editor
