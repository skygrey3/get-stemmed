#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace stem_editor {

// Linear gain ramp with the same semantics as juce::SmoothedValue<float, Linear> (which the headless
// tests cannot link). Per-sample advance allocates nothing and can run on the audio thread.
class LinearSmoother {
public:
    void reset(float value = 0.0f) noexcept {
        current_ = value;
        target_ = value;
        step_ = 0.0f;
        remaining_ = 0;
    }

    void setTarget(float target, int rampSamples) noexcept {
        // Re-issuing the same target (every processBlock does) must not restart the ramp, or it
        // would never reach the target: it would decay towards it asymptotically.
        if (target == target_) {
            return;
        }

        target_ = target;
        if (rampSamples <= 0 || target == current_) {
            current_ = target;
            step_ = 0.0f;
            remaining_ = 0;
            return;
        }
        remaining_ = rampSamples;
        step_ = (target - current_) / static_cast<float>(rampSamples);
    }

    float next() noexcept {
        if (remaining_ > 0) {
            --remaining_;
            current_ = remaining_ == 0 ? target_ : current_ + step_;
        }
        return current_;
    }

    [[nodiscard]] float current() const noexcept { return current_; }
    [[nodiscard]] float target() const noexcept { return target_; }
    [[nodiscard]] bool isSmoothing() const noexcept { return remaining_ > 0; }

private:
    float current_ = 0.0f;
    float target_ = 0.0f;
    float step_ = 0.0f;
    int remaining_ = 0;
};

// The per-stem mixer controls the transport reads. The pointers stay valid for the transport's whole
// life (they point at AudioProcessorValueTreeState raw parameter atomics in the plugin, and at plain
// atomics in the tests), so no ownership hand-off happens while audio is running.
struct StemMixControls {
    static constexpr std::size_t kMaxStems = 8;

    std::size_t count = 0;
    const std::atomic<float>* gain[kMaxStems]{};
    const std::atomic<float>* mute[kMaxStems]{};
    const std::atomic<float>* solo[kMaxStems]{};

    void set(std::size_t index, const std::atomic<float>* gainValue,
             const std::atomic<float>* muteValue,
             const std::atomic<float>* soloValue) noexcept {
        if (index >= kMaxStems) {
            return;
        }
        gain[index] = gainValue;
        mute[index] = muteValue;
        solo[index] = soloValue;
        count = std::max(count, index + 1);
    }
};

} // namespace stem_editor
