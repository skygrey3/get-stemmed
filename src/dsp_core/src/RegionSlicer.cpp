#include <dsp_core/RegionSlicer.h>

#include <algorithm>
#include <cstddef>

namespace stem_editor {

bool RegionPlan::isValid() const noexcept {
    return totalSamples > 0 && selection.start >= 0 && selection.end >= selection.start &&
           selection.end <= totalSamples && padded.start >= 0 && padded.end <= totalSamples &&
           padded.start <= selection.start && padded.end >= selection.end &&
           splice.start >= padded.start && splice.end <= padded.end &&
           splice.start <= selection.start && splice.end >= selection.end &&
           fadeIn >= 0 && fadeOut >= 0;
}

RegionPlan planRegion(std::int64_t totalSamples, SelectionRange selection, double sampleRate,
                      double contextPadSeconds, double fadeSeconds) {
    RegionPlan plan;

    // Left unassigned on purpose: an invalid plan has totalSamples == 0, so isValid() can never
    // mistake defaulted fields for a real plan.
    if (totalSamples <= 0 || selection.start < 0 || selection.end < selection.start ||
        selection.end > totalSamples || !(sampleRate > 0.0)) {
        return plan;
    }

    plan.totalSamples = totalSamples;
    plan.selection = selection;
    plan.fadeLength = fadeLengthFor(sampleRate, fadeSeconds);

    const auto pad = fadeLengthFor(sampleRate, contextPadSeconds);
    const auto padBefore = std::min(pad, plan.selection.start);
    const auto padAfter = std::min(pad, totalSamples - plan.selection.end);
    plan.padded = SelectionRange{plan.selection.start - padBefore, plan.selection.end + padAfter};

    // The fades live inside the pad, so the whole selection is processed audio.
    auto fadeIn = std::min(plan.fadeLength, padBefore);
    auto fadeOut = std::min(plan.fadeLength, padAfter);

    // A selection shorter than both fades splits what it has between them.
    const auto length = plan.selection.length();
    if (fadeIn + fadeOut > length) {
        fadeIn = std::min(fadeIn, length / 2);
        fadeOut = std::min(fadeOut, length - fadeIn);
    }

    plan.fadeIn = fadeIn;
    plan.fadeOut = fadeOut;
    plan.splice = SelectionRange{plan.selection.start - fadeIn, plan.selection.end + fadeOut};
    return plan;
}

AudioBuffer extractPadded(const AudioView& source, const RegionPlan& plan) {
    if (!source.isValid() || !plan.isValid()) {
        return {};
    }

    const auto length = plan.padded.length();
    AudioBuffer padded(source.numChannels, length, source.sampleRate);
    for (int c = 0; c < source.numChannels; ++c) {
        const auto* from = source.channels[c] + plan.padded.start;
        std::copy_n(from, static_cast<std::size_t>(length), padded.channelData(c));
    }
    return padded;
}

AudioBuffer trimToSplice(const AudioBuffer& separatedPadded, const RegionPlan& plan) {
    if (!plan.isValid() || separatedPadded.numChannels() <= 0) {
        return {};
    }

    const auto offset = plan.splice.start - plan.padded.start;
    const auto length = plan.splice.length();
    if (offset < 0 || offset + length > separatedPadded.numSamples()) {
        return {};
    }

    AudioBuffer splice(separatedPadded.numChannels(), length, separatedPadded.sampleRate());
    for (int c = 0; c < splice.numChannels(); ++c) {
        const auto* from = separatedPadded.channelData(c) + offset;
        std::copy_n(from, static_cast<std::size_t>(length), splice.channelData(c));
    }
    return splice;
}

void spliceWithCrossfade(AudioBuffer& target, const AudioBuffer& spliceAudio, const RegionPlan& plan,
                         FadeCurve curve) {
    if (!plan.isValid() || target.numChannels() <= 0 || target.numSamples() != plan.totalSamples) {
        return;
    }

    const auto length = plan.splice.length();
    if (length <= 0 || spliceAudio.numChannels() != target.numChannels() ||
        spliceAudio.numSamples() != length) {
        return;
    }

    const auto base = plan.splice.start;
    const auto fadeIn = plan.fadeIn;
    const auto fadeOut = plan.fadeOut;

    for (int c = 0; c < target.numChannels(); ++c) {
        float* out = target.channelData(c);
        const float* in = spliceAudio.channelData(c);

        for (std::int64_t i = 0; i < fadeIn; ++i) {
            const auto t = (static_cast<double>(i) + 0.5) / static_cast<double>(fadeIn);
            out[base + i] = out[base + i] * fadeGainOut(curve, t) + in[i] * fadeGainIn(curve, t);
        }

        for (std::int64_t i = fadeIn; i < length - fadeOut; ++i) {
            out[base + i] = in[i];
        }

        for (std::int64_t i = length - fadeOut; i < length; ++i) {
            const auto t =
                (static_cast<double>(i - (length - fadeOut)) + 0.5) / static_cast<double>(fadeOut);
            out[base + i] = out[base + i] * fadeGainIn(curve, t) + in[i] * fadeGainOut(curve, t);
        }
    }
}

} // namespace stem_editor
