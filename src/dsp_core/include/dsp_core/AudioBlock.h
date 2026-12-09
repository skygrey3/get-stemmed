#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace get_stemmed {

// Non-owning, planar view of audio: channel `c` starts at `channels[c]` and holds `numSamples`
// floats. Constructed from an AudioBuffer or from anything that keeps its pointers alive.
struct AudioView {
    const float* const* channels = nullptr;
    int numChannels = 0;
    std::int64_t numSamples = 0;
    double sampleRate = 0.0;

    [[nodiscard]] bool isValid() const noexcept {
        return channels != nullptr && numChannels > 0 && numSamples >= 0 && sampleRate > 0.0;
    }
};

// Pre-allocated planar buffer for work that happens off the real-time thread (worker thread,
// tests, offline tools). Allocation happens only in the constructors and in resize().
class AudioBuffer {
public:
    AudioBuffer() = default;
    AudioBuffer(int numChannels, std::int64_t numSamples, double sampleRate);

    void resize(int numChannels, std::int64_t numSamples, double sampleRate);
    void clear() noexcept;

    [[nodiscard]] int numChannels() const noexcept { return numChannels_; }
    [[nodiscard]] std::int64_t numSamples() const noexcept { return numSamples_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }

    float* channelData(int channel) noexcept {
        return samples_.data() + static_cast<std::size_t>(channel) *
                                     static_cast<std::size_t>(numSamples_);
    }
    const float* channelData(int channel) const noexcept {
        return samples_.data() + static_cast<std::size_t>(channel) *
                                     static_cast<std::size_t>(numSamples_);
    }

    // Returns a view over the buffer. The channel pointer table is built in resize(), so this is
    // allocation-free and safe to call from the audio thread on an immutable buffer. Never call
    // resize() on a buffer the audio thread is reading.
    [[nodiscard]] AudioView view() const;

private:
    std::vector<float> samples_;
    mutable std::vector<const float*> channelPointers_;
    int numChannels_ = 0;
    std::int64_t numSamples_ = 0;
    double sampleRate_ = 0.0;
};

} // namespace get_stemmed
