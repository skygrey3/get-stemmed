#pragma once

#include <dsp_core/AudioBlock.h>

#include <cstdint>

namespace stem_editor {

// Offline sample-rate conversion (worker thread / tools only, never the audio thread).
//
// Windowed-sinc (Kaiser) interpolation with a polyphase kernel table: the table is built once per
// call and the output length is exactly llround(samples * targetRate / sourceRate), so a resampled
// snapshot always line up with the region math done at the source rate.
enum class ResampleQuality {
    Fast, // 8 taps per side
    Good, // 16 taps per side (default)
    Best, // 32 taps per side
};

[[nodiscard]] std::int64_t resampledLength(std::int64_t sourceSamples, double sourceRate,
                                           double targetRate) noexcept;

// Resamples into `out`, which is resized to resampledLength(). Returns false for invalid input;
// `out` is left empty then.
bool resample(const AudioView& input, double targetRate, AudioBuffer& out,
              ResampleQuality quality = ResampleQuality::Good);

} // namespace stem_editor
