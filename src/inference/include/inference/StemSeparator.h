#pragma once

#include <dsp_core/AudioBlock.h>
#include <dsp_core/Crossfade.h>
#include <dsp_core/RegionSlicer.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stem_editor {

using ProgressCallback = std::function<void(float fraction)>;
using CancelCallback = std::function<bool()>;

struct SeparationRequest {
    AudioView input;
    int shifts = 0;      // random time shifts averaged. 0 = one deterministic pass.
    float overlap = -1.0f; // segment overlap. Negative = the model's own default.
    std::uint32_t seed = 0;
};

struct StemResult {
    std::vector<std::string> names;
    std::vector<AudioBuffer> stems; // planar, input sample rate, input length

    [[nodiscard]] bool isValid() const noexcept;
};

// Every backend (stems.cpp/ggml today, another runtime later) implements this interface. The plugin
// and the offline tools talk only to this interface, never to a specific runtime.
class IStemSeparator {
public:
    virtual ~IStemSeparator() = default;

    [[nodiscard]] virtual std::string modelName() const = 0;
    [[nodiscard]] virtual std::size_t stemCount() const noexcept = 0;
    [[nodiscard]] virtual const char* stemName(std::size_t index) const = 0;

    // Blocking, worker-thread only. Returns false on failure or cancellation, and leaves
    // `result` empty. Progress arrives between segments, never from the audio thread.
    virtual bool separate(const SeparationRequest& request, StemResult& result,
                          const ProgressCallback& onProgress,
                          const CancelCallback& shouldCancel) = 0;

    // Blocking, worker-thread only. Pays a backend's cold-start cost (a Vulkan pipeline compile can
    // take seconds on the first run) so the first real separation does not. The default is a no-op,
    // which is correct for every backend without a warm-up cost.
    virtual bool warmUp(std::string& error, const CancelCallback& shouldCancel = {}) {
        error.clear();
        (void)shouldCancel;
        return true;
    }

    // "Vulkan0", "CPU", ... for the UI badge. Empty when the backend has nothing to report.
    [[nodiscard]] virtual std::string backendName() const { return {}; }
};

// Pass-through separator: one stem named "mix" that is a copy of the input. Used by the offline
// pipeline tests so the region/splice contract is verified without a model or a GPU.
class IdentitySeparator final : public IStemSeparator {
public:
    [[nodiscard]] std::string modelName() const override { return "identity"; }
    [[nodiscard]] std::size_t stemCount() const noexcept override { return 1; }
    [[nodiscard]] const char* stemName(std::size_t index) const override {
        return index == 0 ? "mix" : nullptr;
    }
    bool separate(const SeparationRequest& request, StemResult& result,
                  const ProgressCallback& onProgress,
                  const CancelCallback& shouldCancel) override;
};

// One regional separation, end to end: plan the region, extract the padded window, run the
// separator, trim back to the splice window and crossfade it into the target buffer.
class RegionalSeparator {
public:
    explicit RegionalSeparator(IStemSeparator& separator, double contextPadSeconds = 1.0,
                               double fadeSeconds = 0.02);

    // `target` is the full-length destination with the same layout as `source`. It keeps every sample
    // outside plan.splice. Returns false on an empty selection, a model failure or a cancellation, and
    // then leaves `target` untouched.
    bool separateRegion(const AudioView& source, SelectionRange selection, FadeCurve curve,
                        AudioBuffer& target, const ProgressCallback& onProgress = {},
                        const CancelCallback& shouldCancel = {});

    // Every stem in one pass: `targets` must have one full-length buffer per stem, in model order.
    bool separateRegionStems(const AudioView& source, SelectionRange selection, FadeCurve curve,
                             std::vector<AudioBuffer>& targets,
                             const ProgressCallback& onProgress = {},
                             const CancelCallback& shouldCancel = {});

    [[nodiscard]] const std::string& lastError() const noexcept { return lastError_; }
    [[nodiscard]] std::int64_t lastPaddedSamples() const noexcept { return lastPaddedSamples_; }
    [[nodiscard]] std::int64_t lastSpliceSamples() const noexcept { return lastSpliceSamples_; }
    [[nodiscard]] std::uint32_t lastSeed() const noexcept { return lastSeed_; }
    void setSeed(std::uint32_t seed) noexcept { seed_ = seed; }

private:
    IStemSeparator& separator_;
    double contextPadSeconds_;
    double fadeSeconds_;
    std::uint32_t seed_ = 0x5EEDu;
    std::string lastError_;
    std::int64_t lastPaddedSamples_ = 0;
    std::int64_t lastSpliceSamples_ = 0;
    std::uint32_t lastSeed_ = 0;
};

} // namespace stem_editor
