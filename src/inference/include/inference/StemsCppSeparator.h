#pragma once

#include <inference/StemSeparator.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace stem_editor {

enum class StemsDevice {
    Auto, // best GPU, falling back to the CPU
    Cpu,  // force "cpu"
    Gpu   // best GPU; isGpuBackend() tells you whether it actually got one
};

// <workspace>/tools/stems-runtime, from CMake; STEM_EDITOR_STEMS_RUNTIME_DIR overrides it.
[[nodiscard]] std::filesystem::path defaultStemsRuntimeDirectory();

// Resolution order: STEM_EDITOR_STEMS_RUNTIME_DIR, then an installed runtime registered under
// HKCU\Software\StemEditorDev\StemEditor "RuntimeDir" (used only when stems.dll is actually there),
// then the CMake default. `error`, when given, explains a miss. The DLLs are never expected beside
// StemEditor.vst3.
[[nodiscard]] std::filesystem::path resolveStemsRuntimeDirectory(std::string* error = nullptr);

// Loads a stems.cpp GGUF through the runtime's C ABI (libstems_v1.h).
//
// The runtime is a normal DLL in its own folder: stems.dll and its stems-ggml*.dll backends are
// opened with a DLL_LOAD_DIR search, so they never have to sit beside StemEditor.vst3 and cannot
// collide with another plugin's ggml build. The library resamples to 44.1 kHz internally and back to
// the input rate, so a stem always has the input's length and sample rate.
class StemsCppSeparator final : public IStemSeparator {
public:
    explicit StemsCppSeparator(std::filesystem::path modelPath, StemsDevice device = StemsDevice::Auto);
    ~StemsCppSeparator() override;

    StemsCppSeparator(const StemsCppSeparator&) = delete;
    StemsCppSeparator& operator=(const StemsCppSeparator&) = delete;

    // Opens the runtime and creates the model context. False + `error` on any failure.
    bool load(std::string& error);
    void unload() noexcept;
    [[nodiscard]] bool isLoaded() const noexcept;

    [[nodiscard]] std::string modelName() const override;
    [[nodiscard]] std::size_t stemCount() const noexcept override;
    [[nodiscard]] const char* stemName(std::size_t index) const override;

    bool separate(const SeparationRequest& request, StemResult& result,
                  const ProgressCallback& onProgress,
                  const CancelCallback& shouldCancel) override;

    // Runs one short, quiet separation so the GPU backend compiles its pipelines now rather than in
    // the first real job. Cancellable between segments; false + `error` on failure.
    bool warmUp(std::string& error, const CancelCallback& shouldCancel = {}) override;

    // "Vulkan0", "CPU", ... as ggml reports it.
    [[nodiscard]] std::string backendName() const;
    [[nodiscard]] bool isGpuBackend() const noexcept;
    [[nodiscard]] std::int64_t segmentSamples() const noexcept;
    [[nodiscard]] const std::string& lastError() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Resolves a pinned model id, verifies its SHA-256, loads it. Null on failure, with `error` set.
std::unique_ptr<StemsCppSeparator> openModel(const std::string& modelId, StemsDevice device,
                                             std::string& error);

} // namespace stem_editor
