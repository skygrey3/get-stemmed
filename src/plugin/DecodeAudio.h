#pragma once

#include <dsp_core/AudioBlock.h>
#include <dsp_core/MemoryBudget.h>

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>

namespace get_stemmed::plugin {

// Decodes any file a juce::AudioFormatManager understands into a planar buffer at its own rate.
//
// MP3 (and VBR formats generally) report an *estimated* lengthInSamples: it can be longer than the
// real data (ID3 tags, LAME padding) or shorter. This decoder therefore never insists on exactly the
// declared frame count:
//   * it reads one chunk at a time up to the estimate, and it accepts a short final read,
//   * it trims the zero tail a too-long estimate produces (using the last non-silent frame),
//   * it keeps probing past a too-short estimate while real audio keeps arriving.
// Only a first read that yields nothing, or a genuinely invalid sample, is an error.
//
// `frameLimit` (0 = unlimited) is a hard memory budget, never a trim point. A file that would pass
// it is rejected with an error that names the memory it needs and the memory that is free.
// Returns false with `error` set.
inline bool decodeAudioFile(juce::AudioFormatReader& reader, AudioBuffer& out, std::string& error,
                            int maxChannels = 2, std::int64_t frameLimit = 0,
                            std::int64_t availableBytes = 0) {
    error.clear();
    out = {};

    const auto declared = std::max<std::int64_t>(0, static_cast<std::int64_t>(reader.lengthInSamples));
    const auto rate = reader.sampleRate;
    const auto channels = static_cast<int>(std::min<unsigned>(
        static_cast<unsigned>(std::max(1, maxChannels)), reader.numChannels));

    if (channels <= 0 || !(rate > 0.0)) {
        error = "the file contains no audio";
        return false;
    }

    const auto budgeted = frameLimit > 0;
    const auto limit = budgeted ? frameLimit : std::numeric_limits<std::int64_t>::max();
    constexpr int kChunkFrames = 65536;

    const auto overBudget = [&](std::int64_t frames) {
        error = "the clip needs about " +
                get_stemmed::formatBytes(get_stemmed::audioBufferBytes(frames, channels)) +
                ", and " + get_stemmed::formatBytes(availableBytes) + " is free";
        return false;
    };

    if (budgeted && declared > limit) {
        return overBudget(declared);
    }

    AudioBuffer decoded(channels,
                        std::max<std::int64_t>(kChunkFrames, std::min(declared, limit)), rate);
    juce::AudioBuffer<float> block(channels, kChunkFrames);

    const auto ensureCapacity = [&decoded, channels, rate](std::int64_t frames) {
        if (decoded.numSamples() >= frames) {
            return;
        }
        AudioBuffer grown(channels, frames, rate);
        for (int c = 0; c < channels; ++c) {
            std::copy_n(decoded.channelData(c), static_cast<std::size_t>(decoded.numSamples()),
                        grown.channelData(c));
        }
        decoded = std::move(grown);
    };

    std::int64_t position = 0;
    std::int64_t realEnd = 0;

    const auto consume = [&](int count) {
        ensureCapacity(position + count);

        for (int c = 0; c < channels; ++c) {
            std::copy_n(block.getReadPointer(c), static_cast<std::size_t>(count),
                        decoded.channelData(c) + position);
        }

        for (int i = count - 1; i >= 0; --i) {
            bool nonZero = false;
            for (int c = 0; c < channels && !nonZero; ++c) {
                nonZero = block.getSample(c, i) != 0.0f;
            }
            if (nonZero) {
                realEnd = position + i + 1;
                break;
            }
        }

        position += count;
    };

    const auto readBlock = [&](int count) {
        block.setSize(channels, count, false, false, true);
        return reader.read(&block, 0, count, position, true, true);
    };

    // Pass 1: up to the declared length. A failed read here means the estimate was too long.
    while (position < declared && position < limit) {
        const auto want = static_cast<int>(
            std::min<std::int64_t>(kChunkFrames, std::min(declared, limit) - position));

        if (!readBlock(want)) {
            break;
        }
        consume(want);
    }

    // Pass 2: the estimate may be too short (MP3 without an exact index). Keep going while real audio
    // arrives. A chunk of pure padding ends the file.
    while (position < limit) {
        const auto want =
            static_cast<int>(std::min<std::int64_t>(kChunkFrames, limit - position));
        if (want <= 0 || !readBlock(want)) {
            break;
        }

        bool anyAudio = false;
        for (int i = 0; i < want && !anyAudio; ++i) {
            for (int c = 0; c < channels && !anyAudio; ++c) {
                anyAudio = block.getSample(c, i) != 0.0f;
            }
        }
        if (!anyAudio) {
            break;
        }

        consume(want);
    }

    if (position <= 0) {
        error = "the file could not be decoded";
        return false;
    }

    // The budget stopped the read, not the file. One more chunk with audio in it means a rejection.
    if (budgeted && position >= limit) {
        bool moreAudio = false;
        if (readBlock(kChunkFrames)) {
            for (int i = 0; i < kChunkFrames && !moreAudio; ++i) {
                for (int c = 0; c < channels && !moreAudio; ++c) {
                    moreAudio = block.getSample(c, i) != 0.0f;
                }
            }
        }

        if (moreAudio) {
            return overBudget(limit);
        }
    }

    // Keep the declared length when the decoder agrees with it. Otherwise keep the real audio and
    // drop the zero padding that a stale estimate leaves behind.
    //   * read stopped short of the estimate  -> the estimate was too long: keep only real audio
    //   * read reached/passed the estimate    -> keep the estimate, plus any audio past it
    const auto frames = position < declared
                            ? realEnd
                            : std::min<std::int64_t>(position, std::max(declared, realEnd));

    if (frames <= 0) {
        error = "the file decoded to silence";
        return false;
    }

    ensureCapacity(frames);
    for (int c = 0; c < channels; ++c) {
        const auto* samples = decoded.channelData(c);
        for (std::int64_t i = 0; i < frames; ++i) {
            if (!std::isfinite(samples[i])) {
                error = "the decoder produced an invalid sample";
                return false;
            }
        }
    }

    AudioBuffer trimmed(channels, frames, rate);
    for (int c = 0; c < channels; ++c) {
        std::copy_n(decoded.channelData(c), static_cast<std::size_t>(frames),
                    trimmed.channelData(c));
    }

    out = std::move(trimmed);
    return true;
}

} // namespace get_stemmed::plugin
