#include "TestAudio.h"

#include <catch2/catch_test_macros.hpp>

#include <dsp_core/RegionSlicer.h>
#include <dsp_core/SampleChecks.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>

using namespace stem_editor;

namespace {

constexpr double kEpsilon = 1e-6;

AudioBuffer makeRegionFixture(int channels, std::int64_t total, double sampleRate) {
    return testaudio::makeSine(channels, total, sampleRate);
}

// Runs the plan/extract/trim/splice chain over an identity "separation" of the source.
AudioBuffer identitySplice(const AudioBuffer& source, SelectionRange selection, FadeCurve curve) {
    const auto plan = planRegion(source.numSamples(), selection, source.sampleRate());
    REQUIRE(plan.isValid());

    AudioBuffer target = testaudio::copyOf(source);
    const auto padded = extractPadded(source.view(), plan);
    const auto splice = trimToSplice(padded, plan);
    spliceWithCrossfade(target, splice, plan, curve);
    return target;
}

} // namespace

TEST_CASE("planRegion pads by one second and puts the fades inside the pad", "[region]") {
    constexpr double sr = 44100.0;
    const auto total = static_cast<std::int64_t>(sr * 10.0);
    const auto plan = planRegion(total, SelectionRange{88200, 176400}, sr);

    REQUIRE(plan.isValid());
    CHECK(plan.totalSamples == total);
    CHECK(plan.selection.start == 88200);
    CHECK(plan.selection.end == 176400);
    CHECK(plan.fadeLength == 882);

    // 1 s of context on both sides, clamped only by the file bounds.
    CHECK(plan.padded.start == 44100);
    CHECK(plan.padded.end == 220500);

    // 20 ms fades sit just outside the selection, inside the padded window.
    CHECK(plan.fadeIn == 882);
    CHECK(plan.fadeOut == 882);
    CHECK(plan.splice.start == 88200 - 882);
    CHECK(plan.splice.end == 176400 + 882);
    CHECK(plan.splice.start >= plan.padded.start);
    CHECK(plan.splice.end <= plan.padded.end);
}

TEST_CASE("planRegion clamps the context pad at the start of the file", "[region]") {
    constexpr double sr = 44100.0;
    const auto total = static_cast<std::int64_t>(sr * 10.0);
    const auto plan = planRegion(total, SelectionRange{0, 44100}, sr);

    REQUIRE(plan.isValid());
    CHECK(plan.padded.start == 0);
    CHECK(plan.padded.end == 88200);
    CHECK(plan.fadeIn == 0);
    CHECK(plan.fadeOut == 882);
    CHECK(plan.splice.start == 0);
    CHECK(plan.splice.end == 44982);
}

TEST_CASE("planRegion clamps the context pad at the end of the file", "[region]") {
    constexpr double sr = 44100.0;
    const auto total = static_cast<std::int64_t>(sr * 10.0);
    const auto plan = planRegion(total, SelectionRange{total - 44100, total}, sr);

    REQUIRE(plan.isValid());
    CHECK(plan.padded.end == total);
    CHECK(plan.padded.start == total - 88200);
    CHECK(plan.fadeOut == 0);
    CHECK(plan.fadeIn == 882);
    CHECK(plan.splice.end == total);
}

TEST_CASE("planRegion splits the fades for selections shorter than two fades", "[region]") {
    constexpr double sr = 44100.0;
    const auto total = static_cast<std::int64_t>(sr * 2.0);
    const auto plan = planRegion(total, SelectionRange{1000, 1500}, sr);

    REQUIRE(plan.isValid());
    CHECK(plan.selection.length() == 500);
    CHECK(plan.fadeIn == 250);
    CHECK(plan.fadeOut == 250);

    // The two fades cover the whole selection and meet in its middle: no untouched interior.
    CHECK(plan.splice.start == 750);
    CHECK(plan.splice.end == 1750);
    CHECK(plan.splice.length() == plan.selection.length() + 500);
    CHECK(plan.fadeIn + plan.fadeOut == plan.selection.length());
}

TEST_CASE("planRegion rejects selections outside the buffer", "[region]") {
    CHECK_FALSE(planRegion(0, SelectionRange{0, 0}, 44100.0).isValid());
    CHECK_FALSE(planRegion(44100, SelectionRange{-5, 100}, 44100.0).isValid());
    CHECK_FALSE(planRegion(44100, SelectionRange{0, 44101}, 44100.0).isValid());
    CHECK_FALSE(planRegion(44100, SelectionRange{500, 400}, 44100.0).isValid());
    CHECK_FALSE(planRegion(44100, SelectionRange{0, 0}, 0.0).isValid());

    // An empty selection is a valid plan; the pipeline refuses it separately.
    CHECK(planRegion(44100, SelectionRange{100, 100}, 44100.0).isValid());
}

TEST_CASE("padded and splice windows keep exact lengths at every rate", "[region]") {
    std::mt19937 rng(0xC0FFEEu);
    const int channelCounts[] = {1, 2};

    for (const double sr : testaudio::kRates) {
        for (const int channels : channelCounts) {
            const auto total = static_cast<std::int64_t>(sr * 2.0);
            const auto source = makeRegionFixture(channels, total, sr);

            std::uniform_int_distribution<std::int64_t> startDist(0, total - 1);
            std::uniform_int_distribution<std::int64_t> lengthDist(1, total);

            for (int trial = 0; trial < 25; ++trial) {
                const auto start = startDist(rng);
                const auto end = std::min(total, start + lengthDist(rng));

                const auto plan = planRegion(total, SelectionRange{start, end}, sr);
                REQUIRE(plan.isValid());
                CHECK(plan.selection.length() == end - start);
                CHECK(plan.splice.length() == plan.selection.length() + plan.fadeIn + plan.fadeOut);

                const auto padded = extractPadded(source.view(), plan);
                CHECK(padded.numChannels() == channels);
                CHECK(padded.numSamples() == plan.padded.length());
                CHECK(padded.sampleRate() == sr);

                const auto splice = trimToSplice(padded, plan);
                CHECK(splice.numSamples() == plan.splice.length());
                CHECK(splice.numSamples() >= plan.selection.length());

                // The extracted pad is a verbatim copy of the source window.
                for (int c = 0; c < channels; ++c) {
                    REQUIRE(std::equal(splice.channelData(c),
                                       splice.channelData(c) + splice.numSamples(),
                                       source.channelData(c) + plan.splice.start));
                }
            }
        }
    }
}

TEST_CASE("a ConstantGain identity splice nulls the buffer", "[region]") {
    for (const double sr : testaudio::kRates) {
        for (const int channels : {1, 2}) {
            const auto total = static_cast<std::int64_t>(sr * 3.0);
            const auto source = makeRegionFixture(channels, total, sr);
            const SelectionRange selection{static_cast<std::int64_t>(sr * 0.5),
                                           static_cast<std::int64_t>(sr * 1.7)};

            const auto result = identitySplice(source, selection, FadeCurve::ConstantGain);

            CHECK(countNonFinite(result.view()) == 0);
            CHECK(testaudio::maxAbsDifference(result.view(), source.view()) < kEpsilon);

            // Inside the selection the samples are copied, not blended: bit-exact.
            CHECK(testaudio::sameSamples(result, source, selection.start, selection.end));
        }
    }
}

TEST_CASE("an EqualPower identity splice stays within +3 dB", "[region]") {
    for (const double sr : testaudio::kRates) {
        const auto total = static_cast<std::int64_t>(sr * 3.0);
        const auto source = makeRegionFixture(2, total, sr);
        const SelectionRange selection{static_cast<std::int64_t>(sr * 0.5),
                                       static_cast<std::int64_t>(sr * 1.7)};

        const auto result = identitySplice(source, selection, FadeCurve::EqualPower);

        CHECK(countNonFinite(result.view()) == 0);
        CHECK(peak(result.view()) <=
              static_cast<float>(std::sqrt(2.0) * static_cast<double>(peak(source.view()))) +
                  1e-6f);

        // Outside the fades every sample is still the source: bit-exact.
        const auto plan = planRegion(total, selection, sr);
        CHECK(testaudio::sameSamples(result, source, 0, plan.splice.start));
        CHECK(testaudio::sameSamples(result, source, plan.splice.end, total));
        CHECK(testaudio::sameSamples(result, source, plan.selection.start + plan.fadeIn,
                                     plan.selection.end - plan.fadeOut));
    }
}

TEST_CASE("splicing never writes outside the splice window", "[region]") {
    constexpr double sr = 44100.0;
    const auto total = static_cast<std::int64_t>(sr * 4.0);
    const auto source = makeRegionFixture(2, total, sr);
    const SelectionRange selection{40000, 90000};

    const auto plan = planRegion(total, selection, sr);
    REQUIRE(plan.isValid());

    // A splice of pure silence: every sample outside the window must stay untouched.
    AudioBuffer target = testaudio::copyOf(source);
    AudioBuffer silence(source.numChannels(), plan.splice.length(), sr);
    spliceWithCrossfade(target, silence, plan, FadeCurve::EqualPower);

    CHECK(testaudio::sameSamples(target, source, 0, plan.splice.start));
    CHECK(testaudio::sameSamples(target, source, plan.splice.end, total));
    CHECK(countNonFinite(target.view()) == 0);

    // ...and the window itself was actually written.
    CHECK_FALSE(testaudio::sameSamples(target, source, plan.selection.start, plan.selection.end));
}

TEST_CASE("a crossfaded splice does not click where a hard splice would", "[region]") {
    constexpr double sr = 44100.0;
    const auto total = static_cast<std::int64_t>(sr * 2.0);

    const auto quiet = testaudio::makeSine(1, total, sr, 220.0, 0.5f);
    const auto loud = testaudio::makeSine(1, total, sr, 220.0, 1.0f);
    // Not on a zero crossing of the 220 Hz sine, so a hard splice really does jump.
    const SelectionRange selection{44250, 66150};

    const auto plan = planRegion(total, selection, sr);
    REQUIRE(plan.isValid());

    // Largest step inside the fade-in window is the local slope; a click is a step far above it.
    const auto largestStepInsideFade = [&](const AudioBuffer& buffer) {
        float worst = 0.0f;
        const auto* data = buffer.channelData(0);
        for (std::int64_t i = plan.splice.start + 1; i < plan.selection.start; ++i) {
            worst = std::max(worst, std::abs(data[i] - data[i - 1]));
        }
        return worst;
    };

    AudioBuffer faded = testaudio::copyOf(quiet);
    const auto padded = extractPadded(loud.view(), plan);
    spliceWithCrossfade(faded, padded, plan, FadeCurve::EqualPower);
    const auto stepAtCrossfadeBoundary =
        std::abs(faded.channelData(0)[plan.splice.start] -
                 faded.channelData(0)[plan.splice.start - 1]);
    CHECK(stepAtCrossfadeBoundary <= largestStepInsideFade(faded) + kEpsilon);

    // The same swap without a fade jumps by the level difference: the check above catches that.
    AudioBuffer hard = testaudio::copyOf(quiet);
    const auto* loudData = loud.channelData(0);
    for (std::int64_t i = plan.splice.start; i < plan.splice.end; ++i) {
        hard.channelData(0)[i] = loudData[i];
    }
    const auto hardStep = std::abs(hard.channelData(0)[plan.splice.start] -
                                   hard.channelData(0)[plan.splice.start - 1]);
    CHECK(hardStep > largestStepInsideFade(hard) + kEpsilon);
}

TEST_CASE("spliced output keeps a flat DC floor and no NaN or Inf", "[region]") {
    for (const double sr : testaudio::kRates) {
        const auto total = static_cast<std::int64_t>(sr * 2.0);
        const auto source = makeRegionFixture(2, total, sr);
        const SelectionRange selection{1000, static_cast<std::int64_t>(sr * 0.9)};

        const auto result = identitySplice(source, selection, FadeCurve::EqualPower);

        CHECK(countNonFinite(result.view()) == 0);
        CHECK(std::abs(dcOffset(result.view()) - dcOffset(source.view())) < 1e-4);
        CHECK(rms(result.view()) > 0.0);
    }
}

TEST_CASE("sanitizeNonFinite repairs NaN and Inf without touching good samples", "[region]") {
    AudioBuffer buffer(2, 64, 48000.0);
    buffer.channelData(0)[5] = std::numeric_limits<float>::quiet_NaN();
    buffer.channelData(0)[6] = std::numeric_limits<float>::infinity();
    buffer.channelData(1)[7] = -std::numeric_limits<float>::infinity();
    buffer.channelData(1)[8] = 0.25f;

    CHECK(countNonFinite(buffer.view()) == 3);
    CHECK(sanitizeNonFinite(buffer) == 3);
    CHECK(countNonFinite(buffer.view()) == 0);
    CHECK(buffer.channelData(1)[8] == 0.25f);
    CHECK(sanitizeNonFinite(buffer) == 0);
}
