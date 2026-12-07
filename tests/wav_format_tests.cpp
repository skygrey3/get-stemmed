#include "TestAudio.h"

#include <catch2/catch_test_macros.hpp>

#include <inference/WavFile.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>

using namespace stem_editor;
namespace fs = std::filesystem;

namespace {

constexpr double kRate = 48000.0;

// Asymmetric stereo: a different waveform per channel, so an interleave or channel-swap bug cannot
// cancel itself out (the mistake that let the original 24-bit noise slip through).
AudioBuffer makeAsymmetricStereo(std::int64_t frames = 4800) {
    AudioBuffer audio(2, frames, kRate);
    for (std::int64_t i = 0; i < frames; ++i) {
        const auto t = static_cast<double>(i) / kRate;
        audio.channelData(0)[i] = static_cast<float>(0.50 * std::sin(2.0 * 3.141592653589793 * 440.0 * t));
        audio.channelData(1)[i] = static_cast<float>(
            0.25 * std::sin(2.0 * 3.141592653589793 * 660.0 * t + 1.1) +
            0.10 * std::sin(2.0 * 3.141592653589793 * 120.0 * t));
    }
    return audio;
}

double snrDb(const AudioView& reference, const AudioView& estimate) {
    double signal = 0.0;
    double noise = 0.0;
    for (int c = 0; c < reference.numChannels; ++c) {
        for (std::int64_t i = 0; i < reference.numSamples; ++i) {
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

fs::path tempFile(const std::string& name) {
    const auto dir = fs::path(STEM_EDITOR_TEST_TEMP_DIR) / "wav-formats";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir / name;
}

} // namespace

TEST_CASE("WAV round trip keeps asymmetric stereo intact at every bit depth", "[inference][wav]") {
    const auto source = makeAsymmetricStereo();

    const auto check = [&](WavSampleFormat format, const char* name, double minimumSnr) {
        const auto path = tempFile(name);

        std::string error;
        REQUIRE(writeWavFile(path, source.view(), format, error));

        AudioBuffer decoded;
        WavFormat info;
        REQUIRE(readWavFile(path, decoded, info, error));
        REQUIRE(decoded.numChannels() == 2);
        REQUIRE(decoded.numSamples() == source.numSamples());

        const auto snr = snrDb(source.view(), decoded.view());
        INFO(name << ": SNR " << snr << " dB");
        CHECK(snr > minimumSnr);
    };

    check(WavSampleFormat::Float32, "roundtrip-32f.wav", 120.0);
    check(WavSampleFormat::Pcm24, "roundtrip-24.wav", 90.0);
    check(WavSampleFormat::Pcm16, "roundtrip-16.wav", 70.0);
}

TEST_CASE("a written file reports the bit depth it was asked for", "[inference][wav]") {
    const auto source = makeAsymmetricStereo(1000);

    const auto check = [&](WavSampleFormat format, int bits, bool floating, const char* name) {
        const auto path = tempFile(name);
        std::string error;
        REQUIRE(writeWavFile(path, source.view(), format, error));

        AudioBuffer decoded;
        WavFormat info;
        REQUIRE(readWavFile(path, decoded, info, error));
        CHECK(info.bitsPerSample == bits);
        CHECK(info.floatingPoint == floating);
    };

    check(WavSampleFormat::Float32, 32, true, "depth-32f.wav");
    check(WavSampleFormat::Pcm24, 24, false, "depth-24.wav");
    check(WavSampleFormat::Pcm16, 16, false, "depth-16.wav");
}

TEST_CASE("writing an out-of-range signal clamps instead of wrapping", "[inference][wav]") {
    AudioBuffer hot(1, 512, kRate);
    for (std::int64_t i = 0; i < 512; ++i) {
        hot.channelData(0)[i] = (i % 2 == 0) ? 1.6f : -1.6f;
    }

    const auto path = tempFile("hot-24.wav");
    std::string error;
    REQUIRE(writeWavFile(path, hot.view(), WavSampleFormat::Pcm24, error));

    AudioBuffer decoded;
    WavFormat info;
    REQUIRE(readWavFile(path, decoded, info, error));

    for (std::int64_t i = 0; i < 512; ++i) {
        CHECK(decoded.channelData(0)[i] <= 1.0f);
        CHECK(decoded.channelData(0)[i] >= -1.0f);
    }
    // A wrapped (overflowed) sample would show up as the opposite sign.
    CHECK(decoded.channelData(0)[0] > 0.9f);
    CHECK(decoded.channelData(0)[1] < -0.9f);
}
