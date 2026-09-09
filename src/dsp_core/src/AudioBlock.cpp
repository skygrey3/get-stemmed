#include <dsp_core/AudioBlock.h>

#include <algorithm>

namespace stem_editor {

AudioBuffer::AudioBuffer(int numChannels, std::int64_t numSamples, double sampleRate) {
    resize(numChannels, numSamples, sampleRate);
}

void AudioBuffer::resize(int numChannels, std::int64_t numSamples, double sampleRate) {
    numChannels_ = numChannels > 0 ? numChannels : 0;
    numSamples_ = numSamples > 0 ? numSamples : 0;
    sampleRate_ = sampleRate;

    samples_.assign(static_cast<std::size_t>(numChannels_) *
                        static_cast<std::size_t>(numSamples_),
                    0.0f);
    channelPointers_.assign(static_cast<std::size_t>(numChannels_), nullptr);
    for (int c = 0; c < numChannels_; ++c) {
        channelPointers_[static_cast<std::size_t>(c)] =
            samples_.data() + static_cast<std::size_t>(c) * static_cast<std::size_t>(numSamples_);
    }
}

void AudioBuffer::clear() noexcept {
    std::fill(samples_.begin(), samples_.end(), 0.0f);
}

AudioView AudioBuffer::view() const {
    channelPointers_.assign(static_cast<std::size_t>(numChannels_), nullptr);
    for (int c = 0; c < numChannels_; ++c) {
        channelPointers_[static_cast<std::size_t>(c)] =
            samples_.data() + static_cast<std::size_t>(c) * static_cast<std::size_t>(numSamples_);
    }

    AudioView view;
    view.channels = channelPointers_.empty() ? nullptr : channelPointers_.data();
    view.numChannels = numChannels_;
    view.numSamples = numSamples_;
    view.sampleRate = sampleRate_;
    return view;
}

} // namespace stem_editor
