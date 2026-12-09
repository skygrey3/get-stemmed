// Reads every export format back through JUCE's own readers - not our dr_wav reader - so a header
// or packing mistake cannot hide behind the writer's matching assumptions. The 24-bit noise bug that
// shipped to the user's DAW passed exactly that way: writer and reader agreed, JUCE did not.

#include "DecodeAudio.h"
#include "EncodeAudio.h"

#include <catch2/catch_test_macros.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <inference/StemExporter.h>
#include <inference/WavFile.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace stem_editor;

namespace {

constexpr double kRate = 48000.0;

// Asymmetric stereo on purpose: identical channels would mask a channel swap, a mono collapse and
// most interleave bugs.
AudioBuffer makeAsymmetricStereo(std::int64_t frames) {
    AudioBuffer audio(2, frames, kRate);
    for (std::int64_t i = 0; i < frames; ++i) {
        const auto t = static_cast<double>(i) / kRate;
        audio.channelData(0)[i] =
            static_cast<float>(0.50 * std::sin(2.0 * 3.141592653589793 * 440.0 * t));
        audio.channelData(1)[i] = static_cast<float>(
            0.25 * std::sin(2.0 * 3.141592653589793 * 660.0 * t + 1.1) +
            0.10 * std::sin(2.0 * 3.141592653589793 * 120.0 * t));
    }
    return audio;
}

double snrDb(const AudioView& reference, const AudioView& estimate) {
    double signal = 0.0;
    double noise = 0.0;
    const auto channels = std::min(reference.numChannels, estimate.numChannels);
    const auto frames = std::min(reference.numSamples, estimate.numSamples);

    for (int c = 0; c < channels; ++c) {
        for (std::int64_t i = 0; i < frames; ++i) {
            const double r = reference.channels[c][i];
            const double e = estimate.channels[c][i];
            signal += r * r;
            noise += (r - e) * (r - e);
        }
    }

    if (noise <= 1e-30) {
        return 300.0;
    }
    return 10.0 * std::log10(signal / noise);
}

juce::File tempDirectory() {
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("stem-editor-format-tests");
    dir.createDirectory();
    return dir;
}

juce::AudioFormatManager& sharedFormats() {
    // AudioFormatManager is not copyable, and it registers its formats in its constructor. One
    // instance for the whole binary is enough and keeps each test case simple.
    static auto* manager = [] {
        auto* created = new juce::AudioFormatManager();
        created->registerBasicFormats();
        return created;
    }();
    return *manager;
}

std::unique_ptr<juce::AudioFormatReader> openWithJuce(const juce::File& file) {
    return std::unique_ptr<juce::AudioFormatReader>(sharedFormats().createReaderFor(file));
}

struct FormatCase {
    ExportFormat format;
    double minimumSnr;
};

} // namespace

TEST_CASE("every export format round trips through JUCE with the right channels", "[juce][format]") {
    const auto source = makeAsymmetricStereo(static_cast<std::int64_t>(kRate)); // 1 s

    const std::vector<FormatCase> cases{
        {ExportFormat::Wav16, 70.0},
        {ExportFormat::Wav24, 90.0},
        {ExportFormat::Wav32Float, 120.0},
        {ExportFormat::Flac16, 70.0},
        {ExportFormat::Flac24, 90.0},
        {ExportFormat::OggVorbis, 25.0}, // lossy: compare the waveform, not the bits
    };

    for (const auto& testCase : cases) {
        const auto label = std::string(exportFormatLabel(testCase.format));
        const auto file = tempDirectory().getChildFile(
            "roundtrip" + juce::String(std::string(exportFormatExtension(testCase.format))));

        file.deleteFile();

        std::string error;
        INFO("format: " << label);
        REQUIRE(plugin::encodeAudioFile(
            std::filesystem::path(file.getFullPathName().toWideCharPointer()), source.view(),
            testCase.format, error));

        auto reader = openWithJuce(file);
        REQUIRE(reader != nullptr);
        CHECK(reader->numChannels == 2);
        CHECK(reader->sampleRate == kRate);
        CHECK(reader->lengthInSamples > 0);

        AudioBuffer decoded;
        std::string decodeError;
        REQUIRE(plugin::decodeAudioFile(*reader, decoded, decodeError, 2, 0));

        CHECK(decoded.numChannels() == 2);
        CHECK(decoded.numSamples() == source.numSamples());

        const auto snr = snrDb(source.view(), decoded.view());
        INFO(label << " SNR: " << snr << " dB");
        CHECK(snr > testCase.minimumSnr);

        // The two channels must stay different: a swap or a mono collapse would still show a high
        // SNR against a symmetric fixture, but not against this one.
        double difference = 0.0;
        for (std::int64_t i = 0; i < decoded.numSamples(); ++i) {
            difference = std::max<double>(difference, std::abs(decoded.channelData(0)[i] -
                                                               decoded.channelData(1)[i]));
        }
        CHECK(difference > 0.2);
    }
}

TEST_CASE("a stale length estimate is not treated as a decode failure", "[juce][mp3]") {
    // MP3 readers report an estimate, and it can be wrong in both directions. A reader that stops
    // early, or keeps going past its own estimate, must still produce exactly the real audio.
    constexpr std::int64_t kRealFrames = 48000; // 1 s at 48 kHz

    struct FakeReader final : juce::AudioFormatReader {
        FakeReader(std::int64_t declared, std::int64_t realFrames, bool padSilenceAtEnd)
            : juce::AudioFormatReader(nullptr, "fake"),
              real_(realFrames),
              padSilence_(padSilenceAtEnd) {
            sampleRate = 48000.0;
            bitsPerSample = 32;
            usesFloatingPointData = false;
            numChannels = 2;
            lengthInSamples = declared;
        }

        bool readSamples(int* const* dest, int numDestChannels, int startOffset,
                         std::int64_t sampleNumberInSource, int numSamples) override {
            const auto available = std::max<std::int64_t>(0, real_ - sampleNumberInSource);
            if (available <= 0) {
                return false; // true end of the stream, regardless of what the estimate said
            }

            const auto frames = static_cast<int>(std::min<std::int64_t>(numSamples, available));
            for (int c = 0; c < numDestChannels; ++c) {
                auto* out = dest[c] + startOffset;
                for (int i = 0; i < frames; ++i) {
                    const auto t = static_cast<double>(sampleNumberInSource + i) / 48000.0;
                    const auto value = 0.4 * std::sin(2.0 * 3.141592653589793 * (440.0 + 220.0 * c) * t);
                    out[i] = static_cast<int>(value * 2147483000.0);
                }
                for (int i = frames; i < numSamples; ++i) {
                    out[i] = 0; // what JUCE does for a partial final read
                }
            }
            (void) padSilence_;
            return true;
        }

        std::int64_t real_ = 0;
        bool padSilence_ = false;
    };

    SECTION("the estimate is longer than the stream") {
        FakeReader reader(kRealFrames * 2, kRealFrames, true);
        AudioBuffer decoded;
        std::string error;
        REQUIRE(plugin::decodeAudioFile(reader, decoded, error, 2, 0));
        CHECK(decoded.numSamples() == kRealFrames);
        CHECK(error.empty());
    }

    SECTION("the estimate is shorter than the stream") {
        FakeReader reader(kRealFrames / 2, kRealFrames, false);
        AudioBuffer decoded;
        std::string error;
        REQUIRE(plugin::decodeAudioFile(reader, decoded, error, 2, 0));
        CHECK(decoded.numSamples() == kRealFrames);
    }

    SECTION("an exact estimate is respected") {
        FakeReader reader(kRealFrames, kRealFrames, false);
        AudioBuffer decoded;
        std::string error;
        REQUIRE(plugin::decodeAudioFile(reader, decoded, error, 2, 0));
        CHECK(decoded.numSamples() == kRealFrames);
        CHECK(decoded.numChannels() == 2);
        CHECK(decoded.sampleRate() == 48000.0);
    }

    SECTION("an empty stream is an error, not an empty buffer") {
        FakeReader reader(0, 0, false);
        AudioBuffer decoded;
        std::string error;
        CHECK_FALSE(plugin::decodeAudioFile(reader, decoded, error, 2, 0));
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("a real MP3 decodes in full through the plugin's decode path", "[juce][mp3]") {
    auto fixturePath = juce::String(STEM_EDITOR_TEST_MP3_DEFAULT);
    const auto overridePath =
        juce::SystemStats::getEnvironmentVariable("STEM_EDITOR_TEST_MP3", {});
    if (overridePath.isNotEmpty()) {
        fixturePath = overridePath;
    }

    const juce::File fixture(fixturePath);
    if (!fixture.existsAsFile()) {
        WARN("no MP3 fixture at " << fixturePath
                                  << " - regenerate it with ffmpeg (see AGENTS.md)");
        return;
    }

    auto reader = openWithJuce(fixture);
    REQUIRE(reader != nullptr);
    CHECK(reader->lengthInSamples > 0);

    // MP3 length is an estimate. The decoder must return the real audio, not fail because the
    // estimate and the decoded stream disagree at the tail (the original bug).
    AudioBuffer decoded;
    std::string error;
    REQUIRE(plugin::decodeAudioFile(*reader, decoded, error, 2, 0));
    CHECK(error.empty());

    CHECK(decoded.numChannels() == 2);
    CHECK(decoded.sampleRate() == 44100.0);

    const auto declared = static_cast<double>(reader->lengthInSamples);
    const auto got = static_cast<double>(decoded.numSamples());
    INFO("declared " << declared << " frames, decoded " << got);
    CHECK(got > declared * 0.9);
    CHECK(got < declared * 1.2);

    double peak = 0.0;
    for (int c = 0; c < decoded.numChannels(); ++c) {
        for (std::int64_t i = 0; i < decoded.numSamples(); ++i) {
            const auto value = decoded.channelData(c)[i];
            REQUIRE(std::isfinite(value));
            peak = std::max(peak, static_cast<double>(std::abs(value)));
        }
    }
    CHECK(peak > 0.05); // a silent decode is not a success
}

TEST_CASE("a decode stops at the memory budget with an error, never with a short clip",
          "[juce][memory]") {
    constexpr std::int64_t kFrames = 48000 * 4; // 4 s at 48 kHz

    struct FakeReader final : juce::AudioFormatReader {
        explicit FakeReader(std::int64_t declared) : juce::AudioFormatReader(nullptr, "fake") {
            sampleRate = 48000.0;
            bitsPerSample = 32;
            usesFloatingPointData = false;
            numChannels = 2;
            lengthInSamples = declared;
        }

        bool readSamples(int* const* dest, int numDestChannels, int startOffset,
                         std::int64_t sampleNumberInSource, int numSamples) override {
            if (sampleNumberInSource >= kFrames) {
                return false; // the real end of the stream
            }

            const auto frames = static_cast<int>(
                std::min<std::int64_t>(numSamples, kFrames - sampleNumberInSource));
            for (int c = 0; c < numDestChannels; ++c) {
                auto* out = dest[c] + startOffset;
                for (int i = 0; i < frames; ++i) {
                    out[i] = 1000 * (c + 1);
                }
                for (int i = frames; i < numSamples; ++i) {
                    out[i] = 0;
                }
            }
            return true;
        }
    };

    constexpr std::int64_t kFree = 8LL * 1024 * 1024 * 1024;

    SECTION("a declared length over the budget fails before the first read") {
        FakeReader reader(kFrames);
        AudioBuffer decoded;
        std::string error;

        CHECK_FALSE(plugin::decodeAudioFile(reader, decoded, error, 2, 48000, kFree));
        CHECK(error.find("needs about") != std::string::npos);
        CHECK(error.find("is free") != std::string::npos);
        CHECK(decoded.numSamples() == 0); // no partial clip is handed on
    }

    SECTION("a stream longer than its estimate stops at the budget with an error") {
        FakeReader reader(48000); // the estimate says 1 s, the stream holds 4 s
        AudioBuffer decoded;
        std::string error;

        CHECK_FALSE(plugin::decodeAudioFile(reader, decoded, error, 2, 48000 * 2, kFree));
        CHECK(error.find("needs about") != std::string::npos);
        CHECK(decoded.numSamples() == 0);
    }

    SECTION("a budget that covers the clip keeps every frame") {
        FakeReader reader(kFrames);
        AudioBuffer decoded;
        std::string error;

        REQUIRE(plugin::decodeAudioFile(reader, decoded, error, 2, kFrames, kFree));
        CHECK(decoded.numSamples() == kFrames);
    }
}
