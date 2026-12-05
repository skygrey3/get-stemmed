#include "TestAudio.h"

#include <catch2/catch_test_macros.hpp>

#include <dsp_core/Resampler.h>

#include <cmath>
#include <cstdint>
#include <vector>

using namespace stem_editor;

namespace {

// Positive-going zero crossings between [begin, end), for a pitch check.
std::int64_t positiveCrossings(const AudioBuffer& buffer, int channel, std::int64_t begin,
                               std::int64_t end) {
    std::int64_t count = 0;
    const auto* data = buffer.channelData(channel);
    for (std::int64_t i = begin + 1; i < end; ++i) {
        if (data[i - 1] <= 0.0f && data[i] > 0.0f) {
            ++count;
        }
    }
    return count;
}

double snrDb(const AudioView& reference, const AudioView& estimate, std::int64_t begin,
             std::int64_t end) {
    double signal = 0.0;
    double noise = 0.0;
    for (int c = 0; c < reference.numChannels; ++c) {
        for (std::int64_t i = begin; i < end; ++i) {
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

} // namespace

TEST_CASE("resampledLength rounds to the exact frame count", "[dsp][resample]") {
    CHECK(resampledLength(44100, 44100.0, 48000.0) == 48000);
    CHECK(resampledLength(48000, 48000.0, 44100.0) == 44100);
    CHECK(resampledLength(1000, 44100.0, 44100.0) == 1000);
    CHECK(resampledLength(0, 44100.0, 48000.0) == 0);
    CHECK(resampledLength(100, 0.0, 48000.0) == 0);
}

TEST_CASE("resample is a bit-exact copy at the same rate", "[dsp][resample]") {
    const auto input = testaudio::makeSine(2, 4800, 44100.0);
    AudioBuffer output;
    REQUIRE(resample(input.view(), 44100.0, output));
    CHECK(output.numSamples() == 4800);
    CHECK(testaudio::maxAbsDifference(output.view(), input.view()) == 0.0);
}

TEST_CASE("resample keeps the pitch and the length", "[dsp][resample]") {
    constexpr double kFrequency = 440.0;
    const auto input = testaudio::makeSine(2, 44100, 44100.0, kFrequency);

    AudioBuffer output;
    REQUIRE(resample(input.view(), 48000.0, output, ResampleQuality::Good));

    REQUIRE(output.numSamples() == 48000);
    CHECK(output.sampleRate() == 48000.0);
    REQUIRE(output.numChannels() == 2);

    const auto crossings = positiveCrossings(output, 0, 2000, 46000);
    const auto measured = static_cast<double>(crossings) * 48000.0 / 44000.0;
    CHECK(std::abs(measured - kFrequency) < 1.0);
}

TEST_CASE("resample round-trips 44.1 -> 48 -> 44.1 within a tight SNR", "[dsp][resample]") {
    const auto input = testaudio::makeSine(1, 44100, 44100.0, 880.0);

    AudioBuffer upsampled;
    REQUIRE(resample(input.view(), 48000.0, upsampled));

    AudioBuffer back;
    REQUIRE(resample(upsampled.view(), 44100.0, back));

    REQUIRE(back.numSamples() == input.numSamples());
    const auto snr = snrDb(input.view(), back.view(), 2000, input.numSamples() - 2000);
    INFO("round-trip SNR: " << snr << " dB");
    CHECK(snr > 60.0);
}

TEST_CASE("resample rejects invalid input", "[dsp][resample]") {
    AudioBuffer output;
    AudioView empty;
    CHECK_FALSE(resample(empty, 48000.0, output));
    CHECK(output.numSamples() == 0);

    const auto input = testaudio::makeSine(1, 100, 44100.0);
    CHECK_FALSE(resample(input.view(), 0.0, output));
}
