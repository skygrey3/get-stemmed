#include <dsp_core/AuditionTransport.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace stem_editor {
namespace {

constexpr std::int64_t kMinLoopFrames = 64;

std::int64_t clampTo(std::int64_t value, std::int64_t low, std::int64_t high) noexcept {
    return value < low ? low : (value > high ? high : value);
}

} // namespace

AuditionTransport::AuditionTransport(SnapshotExchange<PlaybackSnapshot>& exchange) noexcept
    : exchange_(exchange) {
    master_.reset(0.0f);
    for (auto& smoother : stemGain_) {
        smoother.reset(0.0f);
    }
}

void AuditionTransport::prepare(double hostSampleRate) noexcept {
    rampSamples_ = hostSampleRate > 0.0
                       ? std::max(1, static_cast<int>(std::llround(hostSampleRate * kDeclickSeconds)))
                       : 1;
    master_.reset(0.0f);
    for (auto& smoother : stemGain_) {
        smoother.reset(0.0f);
    }
    playing_ = false;
    playingPublished_.store(false, std::memory_order_relaxed);
}

void AuditionTransport::play(std::int64_t fromSourceSample) noexcept {
    TransportCommand command;
    command.type = TransportCommandType::Play;
    command.first = fromSourceSample;
    std::lock_guard<std::mutex> lock(commandMutex_);
    commands_.tryPush(command);
}

void AuditionTransport::stop() noexcept {
    TransportCommand command;
    command.type = TransportCommandType::Stop;
    std::lock_guard<std::mutex> lock(commandMutex_);
    commands_.tryPush(command);
}

void AuditionTransport::seekTo(std::int64_t sourceSample) noexcept {
    TransportCommand command;
    command.type = TransportCommandType::Seek;
    command.first = sourceSample;
    std::lock_guard<std::mutex> lock(commandMutex_);
    commands_.tryPush(command);
}

void AuditionTransport::setLoop(bool enabled, std::int64_t startSourceSample,
                                std::int64_t endSourceSample) noexcept {
    loopStartSource_.store(std::max<std::int64_t>(0, startSourceSample), std::memory_order_relaxed);
    loopEndSource_.store(std::max<std::int64_t>(0, endSourceSample), std::memory_order_relaxed);
    loopEnabledPublished_.store(enabled, std::memory_order_relaxed);

    TransportCommand command;
    command.type = TransportCommandType::SetLoop;
    command.first = startSourceSample;
    command.second = endSourceSample;
    command.flag = enabled;
    std::lock_guard<std::mutex> lock(commandMutex_);
    commands_.tryPush(command);
}

double AuditionTransport::playheadSeconds() const noexcept {
    const auto rate = publishedRate_.load(std::memory_order_acquire);
    if (!(rate > 0.0)) {
        return 0.0;
    }
    return static_cast<double>(publishedPlayhead_.load(std::memory_order_acquire)) / rate;
}

std::int64_t AuditionTransport::playheadSourceSamples() const noexcept {
    const auto rate = publishedRate_.load(std::memory_order_acquire);
    const auto sourceRate = publishedSourceRate_.load(std::memory_order_acquire);
    if (!(rate > 0.0) || !(sourceRate > 0.0)) {
        return 0;
    }
    const auto frames = publishedPlayhead_.load(std::memory_order_acquire);
    return static_cast<std::int64_t>(
        std::llround(static_cast<double>(frames) * sourceRate / rate));
}

std::int64_t AuditionTransport::sourceToFrames(std::int64_t sourceSamples,
                                               const PlaybackSnapshot& snapshot) const noexcept {
    if (!(snapshot.sampleRate > 0.0) || !(snapshot.sourceRate > 0.0) || snapshot.length <= 0) {
        return 0;
    }
    return static_cast<std::int64_t>(std::llround(static_cast<double>(sourceSamples) *
                                                  snapshot.sampleRate / snapshot.sourceRate));
}

std::int64_t AuditionTransport::wrapIndex(std::int64_t frame,
                                          const PlaybackSnapshot& snapshot) const noexcept {
    if (frame < 0) {
        return 0;
    }
    return frame >= snapshot.length ? snapshot.length - 1 : frame;
}

void AuditionTransport::drainCommands() noexcept {
    TransportCommand command;
    while (commands_.tryPop(command)) {
        applyCommand(command);
    }
}

void AuditionTransport::applyCommand(const TransportCommand& command) noexcept {
    const PlaybackSnapshot* snapshot = exchange_.current();

    switch (command.type) {
    case TransportCommandType::Play:
        if (snapshot == nullptr || !snapshot->isPlayable()) {
            return;
        }
        playing_ = true;
        if (command.first >= 0) {
            playhead_ = clampTo(sourceToFrames(command.first, *snapshot), 0, snapshot->length - 1);
        } else if (playhead_ >= snapshot->length || playhead_ < 0) {
            playhead_ = loopEnabled_ ? loopStartFrame_ : 0;
        }
        break;

    case TransportCommandType::Stop:
        playing_ = false;
        break;

    case TransportCommandType::Seek:
        if (snapshot == nullptr || !snapshot->isPlayable()) {
            return;
        }
        playhead_ = clampTo(sourceToFrames(command.first, *snapshot), 0, snapshot->length - 1);
        break;

    case TransportCommandType::SetLoop:
        loopEnabledPublished_.store(command.flag, std::memory_order_relaxed);
        loopStartSource_.store(command.first, std::memory_order_relaxed);
        loopEndSource_.store(command.second, std::memory_order_relaxed);
        if (snapshot != nullptr) {
            recomputeLoopFrames(*snapshot);
        }
        break;
    }
}

void AuditionTransport::recomputeLoopFrames(const PlaybackSnapshot& snapshot) noexcept {
    loopEnabled_ = loopEnabledPublished_.load(std::memory_order_relaxed) &&
                   loopEndSource_.load(std::memory_order_relaxed) >
                       loopStartSource_.load(std::memory_order_relaxed);

    if (!loopEnabled_) {
        return;
    }

    loopStartFrame_ = sourceToFrames(loopStartSource_.load(std::memory_order_relaxed), snapshot);
    loopEndFrame_ = sourceToFrames(loopEndSource_.load(std::memory_order_relaxed), snapshot);

    loopStartFrame_ = clampTo(loopStartFrame_, 0, snapshot.length);
    loopEndFrame_ = clampTo(loopEndFrame_, 0, snapshot.length);

    if (loopEndFrame_ - loopStartFrame_ < kMinLoopFrames ||
        loopStartFrame_ >= snapshot.length) {
        loopEnabled_ = false;
        loopEnabledPublished_.store(false, std::memory_order_relaxed);
    }
}

void AuditionTransport::updateStemTargets(const PlaybackSnapshot& snapshot) noexcept {
    useStems_ = snapshot.hasStems();
    stemCount_ = useStems_ ? static_cast<int>(snapshot.stems.size()) : 1;

    bool anySolo = false;
    if (useStems_ && controls_ != nullptr) {
        for (int stem = 0; stem < stemCount_ && static_cast<std::size_t>(stem) < controls_->count;
             ++stem) {
            const auto* solo = controls_->solo[stem];
            if (solo != nullptr && solo->load(std::memory_order_relaxed) > 0.5f) {
                anySolo = true;
            }
        }
    }

    for (int stem = 0; stem < static_cast<int>(kMaxStems); ++stem) {
        float target = 0.0f;
        if (stem < stemCount_) {
            if (!useStems_) {
                target = 1.0f; // the loaded mix has no per-stem controls yet
            } else if (controls_ != nullptr && static_cast<std::size_t>(stem) < controls_->count &&
                       controls_->gain[stem] != nullptr && controls_->mute[stem] != nullptr &&
                       controls_->solo[stem] != nullptr) {
                const float gain = controls_->gain[stem]->load(std::memory_order_relaxed);
                const bool muted = controls_->mute[stem]->load(std::memory_order_relaxed) > 0.5f;
                const bool soloed = controls_->solo[stem]->load(std::memory_order_relaxed) > 0.5f;
                target = (muted || (anySolo && !soloed)) ? 0.0f : gain;
            } else {
                target = 1.0f;
            }
        }
        stemGain_[static_cast<std::size_t>(stem)].setTarget(target, rampSamples_);
    }
}

void AuditionTransport::acquireSnapshotIfReady() noexcept {
    // Declick guard: finish the old -> new fade and retire the old snapshot before looking at the
    // pending slot, so the audio thread never holds more than two snapshots.
    if (fadeRemaining_ > 0) {
        return;
    }

    PlaybackSnapshot* previous = nullptr;
    if (!exchange_.tryAcquire(previous)) {
        return;
    }

    const PlaybackSnapshot* next = exchange_.current();
    if (next == nullptr) {
        if (previous != nullptr) {
            exchange_.retire(previous);
        }
        return;
    }

    const bool newDocument =
        previous == nullptr || previous->documentId != next->documentId;

    if (previous != nullptr) {
        if (newDocument || !playing_) {
            exchange_.retire(previous);
        } else {
            outgoing_ = previous;
            fadeTotal_ = rampSamples_;
            fadeRemaining_ = fadeTotal_;
        }
    }

    if (newDocument) {
        playhead_ = 0;
    }

    playhead_ = clampTo(playhead_, 0, std::max<std::int64_t>(0, next->length - 1));
    recomputeLoopFrames(*next);
    updateStemTargets(*next);
}

void AuditionTransport::copyPassthrough(const float* const* input, int numInputChannels,
                                        float* const* output, int numOutputChannels,
                                        int numSamples) noexcept {
    for (int channel = 0; channel < numOutputChannels; ++channel) {
        if (channel < numInputChannels && input != nullptr && input[channel] != nullptr) {
            if (output[channel] != input[channel]) {
                std::memcpy(output[channel], input[channel],
                            static_cast<std::size_t>(numSamples) * sizeof(float));
            }
        } else {
            std::fill_n(output[channel], numSamples, 0.0f);
        }
    }
}

void AuditionTransport::publishState(const PlaybackSnapshot* snapshot) noexcept {
    publishedPlayhead_.store(playhead_, std::memory_order_relaxed);
    publishedRate_.store(snapshot != nullptr ? snapshot->sampleRate : 0.0, std::memory_order_relaxed);
    publishedSourceRate_.store(snapshot != nullptr ? snapshot->sourceRate : 0.0,
                               std::memory_order_relaxed);
    publishedLength_.store(snapshot != nullptr ? snapshot->length : 0, std::memory_order_relaxed);
    publishedDocument_.store(snapshot != nullptr ? snapshot->documentId : 0,
                             std::memory_order_relaxed);
    publishedRevision_.store(snapshot != nullptr ? snapshot->revision : 0,
                             std::memory_order_relaxed);
    playingPublished_.store(playing_, std::memory_order_relaxed);
}

void AuditionTransport::advancePlayhead(const PlaybackSnapshot& snapshot) noexcept {
    ++playhead_;

    if (loopEnabled_ && loopEndFrame_ > loopStartFrame_) {
        if (playhead_ >= loopEndFrame_) {
            const auto loopLength = loopEndFrame_ - loopStartFrame_;
            playhead_ = loopStartFrame_ + (playhead_ - loopEndFrame_) % loopLength;
        }
        return;
    }

    if (playhead_ > snapshot.length) {
        playhead_ = snapshot.length;
    }
}

void AuditionTransport::process(const float* const* input, int numInputChannels,
                                float* const* output, int numOutputChannels,
                                int numSamples) noexcept {
    if (numSamples <= 0 || numOutputChannels <= 0) {
        return;
    }

    acquireSnapshotIfReady();
    drainCommands();

    const PlaybackSnapshot* snapshot = exchange_.current();

    if (snapshot == nullptr || !snapshot->isPlayable()) {
        playing_ = false;
        master_.reset(0.0f);
        if (outgoing_ != nullptr) {
            exchange_.retire(outgoing_);
            outgoing_ = nullptr;
            fadeRemaining_ = 0;
        }
        copyPassthrough(input, numInputChannels, output, numOutputChannels, numSamples);
        publishState(nullptr);
        return;
    }

    if (!playing_ && master_.current() <= 0.0f) {
        if (outgoing_ != nullptr) {
            exchange_.retire(outgoing_);
            outgoing_ = nullptr;
            fadeRemaining_ = 0;
        }
        copyPassthrough(input, numInputChannels, output, numOutputChannels, numSamples);
        publishState(snapshot);
        return;
    }

    updateStemTargets(*snapshot);
    master_.setTarget(playing_ ? 1.0f : 0.0f, rampSamples_);

    const auto& snap = *snapshot;
    const auto length = snap.length;

    float gains[kMaxStems]{};

    for (int sample = 0; sample < numSamples; ++sample) {
        const float masterGain = master_.next();

        const bool ended = playhead_ >= length;
        if (ended && playing_) {
            // Ran off the end without a loop: ramp into pass-through instead of cutting.
            playing_ = false;
            master_.setTarget(0.0f, rampSamples_);
        }

        if (!ended) {
            for (int stem = 0; stem < stemCount_; ++stem) {
                gains[stem] = stemGain_[static_cast<std::size_t>(stem)].next();
            }
        }

        const auto index = ended ? length - 1 : wrapIndex(playhead_, snap);
        const auto oldIndex = outgoing_ != nullptr ? wrapIndex(playhead_, *outgoing_) : 0;

        float fadeIn = 1.0f;
        float fadeOut = 0.0f;
        if (outgoing_ != nullptr && fadeTotal_ > 0) {
            fadeIn = 1.0f - static_cast<float>(fadeRemaining_) / static_cast<float>(fadeTotal_);
            fadeOut = 1.0f - fadeIn;
        }

        for (int channel = 0; channel < numOutputChannels; ++channel) {
            float value = 0.0f;

            if (!ended) {
                if (useStems_) {
                    for (int stem = 0; stem < stemCount_; ++stem) {
                        const auto& buffer = *snap.stems[static_cast<std::size_t>(stem)];
                        const int channels = buffer.numChannels();
                        if (channels <= 0) {
                            continue;
                        }
                        const int source = channel < channels ? channel : channels - 1;
                        value += buffer.channelData(source)[index] * gains[stem];
                    }
                } else if (snap.mix != nullptr) {
                    const auto& buffer = *snap.mix;
                    const int channels = buffer.numChannels();
                    if (channels > 0) {
                        const int source = channel < channels ? channel : channels - 1;
                        value = buffer.channelData(source)[index];
                    }
                }

                if (outgoing_ != nullptr) {
                    float oldValue = 0.0f;
                    if (useStems_ && !outgoing_->stems.empty()) {
                        for (int stem = 0;
                             stem < stemCount_ &&
                             static_cast<std::size_t>(stem) < outgoing_->stems.size();
                             ++stem) {
                            const auto& buffer = *outgoing_->stems[static_cast<std::size_t>(stem)];
                            const int channels = buffer.numChannels();
                            if (channels <= 0) {
                                continue;
                            }
                            const int source = channel < channels ? channel : channels - 1;
                            oldValue += buffer.channelData(source)[oldIndex] * gains[stem];
                        }
                    } else if (outgoing_->mix != nullptr) {
                        const auto& buffer = *outgoing_->mix;
                        const int channels = buffer.numChannels();
                        if (channels > 0) {
                            const int source = channel < channels ? channel : channels - 1;
                            oldValue = buffer.channelData(source)[oldIndex];
                        }
                    }
                    value = value * fadeIn + oldValue * fadeOut;
                }
            }

            const float dry = input != nullptr && channel < numInputChannels && input[channel]
                                  ? input[channel][sample]
                                  : 0.0f;
            output[channel][sample] = dry * (1.0f - masterGain) + value * masterGain;
        }

        if (outgoing_ != nullptr) {
            if (--fadeRemaining_ <= 0) {
                exchange_.retire(outgoing_);
                outgoing_ = nullptr;
                fadeRemaining_ = 0;
            }
        }

        if (!ended) {
            advancePlayhead(snap);
        }
    }

    publishState(snapshot);
}

} // namespace stem_editor
