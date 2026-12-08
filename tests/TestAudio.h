#pragma once

#include <dsp_core/AudioBlock.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace testaudio {

constexpr double kRates[] = {44100.0, 48000.0, 96000.0};
constexpr double kPi = 3.14159265358979323846;

inline stem_editor::AudioBuffer makeSine(int channels, std::int64_t length, double sampleRate,
                                        double frequency = 220.0, float amplitude = 0.5f) {
    stem_editor::AudioBuffer buffer(channels, length, sampleRate);
    for (int c = 0; c < channels; ++c) {
        float* data = buffer.channelData(c);
        for (std::int64_t i = 0; i < length; ++i) {
            const auto phase = 2.0 * kPi * frequency * static_cast<double>(i) / sampleRate;
            data[i] = amplitude * static_cast<float>(std::sin(phase));
        }
    }
    return buffer;
}

inline stem_editor::AudioBuffer copyOf(const stem_editor::AudioBuffer& source) {
    stem_editor::AudioBuffer copy(source.numChannels(), source.numSamples(), source.sampleRate());
    for (int c = 0; c < source.numChannels(); ++c) {
        std::copy_n(source.channelData(c), static_cast<std::size_t>(source.numSamples()),
                    copy.channelData(c));
    }
    return copy;
}

// Largest absolute difference between two same-shaped views. Negative when the shapes differ.
inline double maxAbsDifference(const stem_editor::AudioView& a, const stem_editor::AudioView& b) {
    if (a.numChannels != b.numChannels || a.numSamples != b.numSamples) {
        return -1.0;
    }

    double worst = 0.0;
    for (int c = 0; c < a.numChannels; ++c) {
        for (std::int64_t i = 0; i < a.numSamples; ++i) {
            worst = std::max(worst, std::abs(static_cast<double>(a.channels[c][i]) -
                                             static_cast<double>(b.channels[c][i])));
        }
    }
    return worst;
}

inline bool sameSamples(const stem_editor::AudioBuffer& a, const stem_editor::AudioBuffer& b,
                        std::int64_t begin, std::int64_t end) {
    if (a.numChannels() != b.numChannels() || a.numSamples() != b.numSamples()) {
        return false;
    }

    for (int c = 0; c < a.numChannels(); ++c) {
        for (std::int64_t i = begin; i < end; ++i) {
            if (a.channelData(c)[i] != b.channelData(c)[i]) {
                return false;
            }
        }
    }
    return true;
}

} // namespace testaudio
