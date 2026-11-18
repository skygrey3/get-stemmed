#include <inference/StemSeparator.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

namespace stem_editor {

bool StemResult::isValid() const noexcept {
    if (names.size() != stems.size() || stems.empty()) {
        return false;
    }

    const auto& first = stems.front();
    if (first.numChannels() <= 0 || first.numSamples() <= 0) {
        return false;
    }

    for (const auto& stem : stems) {
        if (stem.numChannels() != first.numChannels() ||
            stem.numSamples() != first.numSamples()) {
            return false;
        }
    }
    return true;
}

bool IdentitySeparator::separate(const SeparationRequest& request, StemResult& result,
                                 const ProgressCallback& onProgress,
                                 const CancelCallback& shouldCancel) {
    result = {};
    if (!request.input.isValid()) {
        return false;
    }

    if (shouldCancel && shouldCancel()) {
        return false;
    }

    const auto& input = request.input;
    if (onProgress) {
        onProgress(0.0f);
    }

    AudioBuffer stem(input.numChannels, input.numSamples, input.sampleRate);
    for (int c = 0; c < input.numChannels; ++c) {
        std::copy_n(input.channels[c], static_cast<std::size_t>(input.numSamples),
                    stem.channelData(c));
    }

    if (onProgress) {
        onProgress(0.5f);
    }

    if (shouldCancel && shouldCancel()) {
        return false;
    }

    result.names = {"mix"};
    result.stems.clear();
    result.stems.push_back(std::move(stem));

    if (onProgress) {
        onProgress(1.0f);
    }
    return true;
}

RegionalSeparator::RegionalSeparator(IStemSeparator& separator, double contextPadSeconds,
                                     double fadeSeconds)
    : separator_(separator), contextPadSeconds_(contextPadSeconds), fadeSeconds_(fadeSeconds) {}

bool RegionalSeparator::separateRegion(const AudioView& source, SelectionRange selection,
                                       FadeCurve curve, AudioBuffer& target,
                                       const ProgressCallback& onProgress,
                                       const CancelCallback& shouldCancel) {
    // Moved in and back out so the caller's buffer keeps its contents when the run fails.
    std::vector<AudioBuffer> targets;
    targets.push_back(std::move(target));

    const auto ok =
        separateRegionStems(source, selection, curve, targets, onProgress, shouldCancel);

    target = std::move(targets.front());
    return ok;
}

bool RegionalSeparator::separateRegionStems(const AudioView& source, SelectionRange selection,
                                            FadeCurve curve, std::vector<AudioBuffer>& targets,
                                            const ProgressCallback& onProgress,
                                            const CancelCallback& shouldCancel) {
    lastError_.clear();
    lastPaddedSamples_ = 0;
    lastSpliceSamples_ = 0;

    if (!source.isValid()) {
        lastError_ = "invalid source audio";
        return false;
    }

    if (targets.empty()) {
        lastError_ = "no destination buffers";
        return false;
    }

    const auto plan = planRegion(source.numSamples, selection, source.sampleRate,
                                 contextPadSeconds_, fadeSeconds_);
    if (!plan.isValid()) {
        lastError_ = "selection outside the source audio";
        return false;
    }

    if (plan.selection.length() == 0) {
        lastError_ = "empty selection";
        return false;
    }

    if (targets.size() != separator_.stemCount()) {
        lastError_ = "expected " + std::to_string(separator_.stemCount()) + " destinations, got " +
                     std::to_string(targets.size());
        return false;
    }

    for (auto& target : targets) {
        if (target.numChannels() != source.numChannels || target.numSamples() != source.numSamples ||
            target.sampleRate() != source.sampleRate) {
            target.resize(source.numChannels, source.numSamples, source.sampleRate);
        }
    }

    auto padded = extractPadded(source, plan);
    if (padded.numSamples() != plan.padded.length() || padded.numChannels() <= 0) {
        lastError_ = "could not extract the padded region";
        return false;
    }
    lastPaddedSamples_ = padded.numSamples();

    SeparationRequest request;
    request.input = padded.view();
    request.shifts = 0;
    request.overlap = -1.0f;
    request.seed = seed_;
    lastSeed_ = seed_;

    StemResult result;
    if (!separator_.separate(request, result, onProgress, shouldCancel)) {
        lastError_ = shouldCancel && shouldCancel() ? "cancelled" : "separation failed";
        return false;
    }

    if (!result.isValid()) {
        lastError_ = "separator returned no usable stems";
        return false;
    }

    if (result.stems.size() != targets.size()) {
        lastError_ = "separator returned " + std::to_string(result.stems.size()) +
                     " stems, expected " + std::to_string(targets.size());
        return false;
    }

    for (std::size_t index = 0; index < targets.size(); ++index) {
        const auto& stem = result.stems[index];
        if (stem.numChannels() != source.numChannels || stem.numSamples() != padded.numSamples()) {
            lastError_ = "separator returned audio that does not match the padded region";
            return false;
        }
    }

    // Everything is validated before the first write, so a bad stem cannot leave a half-spliced set.
    for (std::size_t index = 0; index < targets.size(); ++index) {
        auto splice = trimToSplice(result.stems[index], plan);
        if (splice.numSamples() != plan.splice.length()) {
            lastError_ = "could not trim the separated region";
            return false;
        }
        lastSpliceSamples_ = splice.numSamples();
        spliceWithCrossfade(targets[index], splice, plan, curve);
    }

    return true;
}

} // namespace stem_editor
