#pragma once

#include <dsp_core/AudioBlock.h>
#include <dsp_core/Crossfade.h>

#include <cstdint>

namespace stem_editor {

// Half-open sample range: covers [start, end).
struct SelectionRange {
    std::int64_t start = 0;
    std::int64_t end = 0;

    [[nodiscard]] std::int64_t length() const noexcept { return end > start ? end - start : 0; }

    bool operator==(const SelectionRange& other) const noexcept {
        return start == other.start && end == other.end;
    }
};


// How one regional separation maps onto a source buffer.
//
//   padded  : selection + context pad, clamped to the file. This is what the model sees.
//   splice  : selection + the two crossfade tails, always inside `padded`. This is written back.
//   fadeIn  : crossfade length at the splice start (0 when the selection starts the file).
//   fadeOut : crossfade length at the splice end (0 when the selection ends the file).
struct RegionPlan {
    std::int64_t totalSamples = 0;
    SelectionRange selection;
    SelectionRange padded;
    SelectionRange splice;
    std::int64_t fadeLength = 0; // requested fade, before clamping
    std::int64_t fadeIn = 0;
    std::int64_t fadeOut = 0;

    [[nodiscard]] bool isValid() const noexcept;
};

// Plans one regional separation. The selection must be inside [0, totalSamples]; the caller (UI)
// is responsible for clamping it beforehand. An out-of-range selection yields an invalid plan
// rather than a silently clamped one.
[[nodiscard]] RegionPlan planRegion(std::int64_t totalSamples, SelectionRange selection,
                                   double sampleRate, double contextPadSeconds = 1.0,
                                   double fadeSeconds = 0.02);

// Copies the padded window out of the source (what the model separates).
[[nodiscard]] AudioBuffer extractPadded(const AudioView& source, const RegionPlan& plan);

// Copies the splice window out of a separated padded buffer.
[[nodiscard]] AudioBuffer trimToSplice(const AudioBuffer& separatedPadded, const RegionPlan& plan);

// Writes `spliceAudio` into `target` at plan.splice, crossfading the target's existing samples
// against the new ones over plan.fadeIn / plan.fadeOut. Never writes outside plan.splice, and
// never allocates.
void spliceWithCrossfade(AudioBuffer& target, const AudioBuffer& spliceAudio, const RegionPlan& plan,
                         FadeCurve curve);

} // namespace stem_editor
