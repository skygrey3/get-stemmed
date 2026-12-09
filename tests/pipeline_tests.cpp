#include "TestAudio.h"

#include <catch2/catch_test_macros.hpp>

#include <dsp_core/RegionSlicer.h>
#include <dsp_core/SampleChecks.h>
#include <inference/StemSeparator.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

using namespace get_stemmed;

namespace {

// Wraps the identity separator and remembers exactly what the pipeline asked the model to do.
class RecordingSeparator final : public IStemSeparator {
public:
    RecordingSeparator() = default;

    [[nodiscard]] std::string modelName() const override { return "recording"; }
    [[nodiscard]] std::size_t stemCount() const noexcept override { return 1; }
    [[nodiscard]] const char* stemName(std::size_t index) const override {
        return index == 0 ? "mix" : nullptr;
    }

    bool separate(const SeparationRequest& request, StemResult& result,
                  const ProgressCallback& onProgress,
                  const CancelCallback& shouldCancel) override {
        ++calls;
        lastInputSamples = request.input.numSamples;
        lastInputChannels = request.input.numChannels;
        lastSampleRate = request.input.sampleRate;
        lastSeed = request.seed;
        if (request.input.isValid() && request.input.numChannels > 0 && request.input.numSamples > 0) {
            firstSample = request.input.channels[0][0];
            lastSample = request.input.channels[0][request.input.numSamples - 1];
        }

        return identity.separate(request, result, onProgress, shouldCancel);
    }

    IdentitySeparator identity;
    int calls = 0;
    std::int64_t lastInputSamples = 0;
    int lastInputChannels = 0;
    double lastSampleRate = 0.0;
    std::uint32_t lastSeed = 0;
    float firstSample = 0.0f;
    float lastSample = 0.0f;
};

// Behaves like a model that gives up.
class FailingSeparator final : public IStemSeparator {
public:
    [[nodiscard]] std::string modelName() const override { return "failing"; }
    [[nodiscard]] std::size_t stemCount() const noexcept override { return 1; }
    [[nodiscard]] const char* stemName(std::size_t) const override { return "mix"; }
    bool separate(const SeparationRequest&, StemResult& result, const ProgressCallback&,
                  const CancelCallback&) override {
        result = {};
        return false;
    }
};

} // namespace

TEST_CASE("IdentitySeparator exposes one stem named mix", "[pipeline]") {
    IdentitySeparator separator;
    CHECK(separator.modelName() == "identity");
    REQUIRE(separator.stemCount() == 1);
    CHECK(std::string(separator.stemName(0)) == "mix");
    CHECK(separator.stemName(1) == nullptr);

    const auto source = testaudio::makeSine(2, 4800, 48000.0);
    SeparationRequest request;
    request.input = source.view();

    StemResult result;
    REQUIRE(separator.separate(request, result, {}, {}));
    REQUIRE(result.isValid());
    CHECK(result.names.size() == 1);
    REQUIRE(result.stems.size() == 1);
    CHECK(result.stems.front().numSamples() == 4800);
    CHECK(result.stems.front().numChannels() == 2);
    CHECK(testaudio::maxAbsDifference(result.stems.front().view(), source.view()) == 0.0);
}

TEST_CASE("the regional pipeline hands the model exactly the padded window", "[pipeline]") {
    constexpr double sr = 44100.0;
    const auto total = static_cast<std::int64_t>(sr * 5.0);
    const auto source = testaudio::makeSine(2, total, sr);

    const SelectionRange selection{static_cast<std::int64_t>(sr * 2.0),
                                   static_cast<std::int64_t>(sr * 3.0)};
    const auto plan = planRegion(total, selection, sr);
    REQUIRE(plan.isValid());

    RecordingSeparator recording;
    RegionalSeparator pipeline(recording);
    AudioBuffer target(2, total, sr);

    REQUIRE(pipeline.separateRegion(source.view(), selection, FadeCurve::ConstantGain, target));

    CHECK(recording.calls == 1);
    CHECK(recording.lastInputSamples == plan.padded.length());
    CHECK(recording.lastInputSamples == 3 * 44100);
    CHECK(recording.lastInputChannels == 2);
    CHECK(recording.lastSampleRate == sr);
    CHECK(recording.lastSeed == pipeline.lastSeed());
    CHECK(recording.firstSample == source.channelData(0)[plan.padded.start]);
    CHECK(recording.lastSample == source.channelData(0)[plan.padded.end - 1]);

    CHECK(pipeline.lastPaddedSamples() == plan.padded.length());
    CHECK(pipeline.lastSpliceSamples() == plan.splice.length());
    CHECK(pipeline.lastError().empty());
}

TEST_CASE("the regional pipeline splices an identity pass back without artefacts", "[pipeline]") {
    for (const double sr : testaudio::kRates) {
        const auto total = static_cast<std::int64_t>(sr * 3.0);
        const auto source = testaudio::makeSine(2, total, sr);
        const SelectionRange selection{static_cast<std::int64_t>(sr * 0.5),
                                       static_cast<std::int64_t>(sr * 1.5)};

        IdentitySeparator identity;
        RegionalSeparator pipeline(identity);

        // The stem track starts as a copy of the source. The splice replaces the selection.
        AudioBuffer target = testaudio::copyOf(source);

        REQUIRE(pipeline.separateRegion(source.view(), selection, FadeCurve::ConstantGain, target));

        CHECK(target.numSamples() == source.numSamples());
        CHECK(target.sampleRate() == sr);
        CHECK(countNonFinite(target.view()) == 0);
        CHECK(testaudio::maxAbsDifference(target.view(), source.view()) < 1e-6);
        CHECK(std::abs(dcOffset(target.view()) - dcOffset(source.view())) < 1e-4);

        // The selection itself is copied, not blended.
        CHECK(testaudio::sameSamples(target, source, selection.start, selection.end));
    }
}

TEST_CASE("cancellation and model failure both leave the target untouched", "[pipeline]") {
    constexpr double sr = 48000.0;
    const auto total = static_cast<std::int64_t>(sr * 2.0);
    const auto source = testaudio::makeSine(2, total, sr);
    const SelectionRange selection{24000, 48000};

    AudioBuffer target(2, total, sr);
    for (int c = 0; c < target.numChannels(); ++c) {
        std::fill_n(target.channelData(c), static_cast<std::size_t>(total), 0.25f);
    }

    SECTION("cancel") {
        IdentitySeparator identity;
        RegionalSeparator pipeline(identity);

        const bool done = pipeline.separateRegion(source.view(), selection, FadeCurve::EqualPower,
                                                  target, {}, [] { return true; });
        CHECK_FALSE(done);
        CHECK(pipeline.lastError() == "cancelled");

        for (int c = 0; c < target.numChannels(); ++c) {
            for (std::int64_t i = 0; i < total; ++i) {
                REQUIRE(target.channelData(c)[i] == 0.25f);
            }
        }
    }

    SECTION("model failure") {
        FailingSeparator failing;
        RegionalSeparator pipeline(failing);

        CHECK_FALSE(pipeline.separateRegion(source.view(), selection, FadeCurve::EqualPower, target));
        CHECK(pipeline.lastError() == "separation failed");
        CHECK(target.channelData(0)[24000] == 0.25f);
    }
}

TEST_CASE("the pipeline refuses empty and out-of-range selections", "[pipeline]") {
    constexpr double sr = 48000.0;
    const auto total = static_cast<std::int64_t>(sr * 2.0);
    const auto source = testaudio::makeSine(2, total, sr);

    IdentitySeparator identity;
    RegionalSeparator pipeline(identity);
    AudioBuffer target(2, total, sr);

    CHECK_FALSE(pipeline.separateRegion(source.view(), SelectionRange{1000, 1000},
                                        FadeCurve::EqualPower, target));
    CHECK(pipeline.lastError() == "empty selection");

    CHECK_FALSE(pipeline.separateRegion(source.view(), SelectionRange{0, total + 1},
                                        FadeCurve::EqualPower, target));
    CHECK(pipeline.lastError() == "selection outside the source audio");

    CHECK_FALSE(pipeline.separateRegion(AudioView{}, SelectionRange{0, 100}, FadeCurve::EqualPower,
                                        target));
    CHECK(pipeline.lastError() == "invalid source audio");
}

TEST_CASE("a selection at the file edge needs no fade on that side", "[pipeline]") {
    constexpr double sr = 44100.0;
    const auto total = static_cast<std::int64_t>(sr * 2.0);
    const auto source = testaudio::makeSine(1, total, sr);

    const auto plan = planRegion(total, SelectionRange{0, total / 2}, sr);
    REQUIRE(plan.isValid());
    CHECK(plan.fadeIn == 0);
    CHECK(plan.padded.start == 0);
    CHECK(plan.splice.start == 0);

    IdentitySeparator identity;
    RegionalSeparator pipeline(identity);
    AudioBuffer target(1, total, sr);
    REQUIRE(pipeline.separateRegion(source.view(), SelectionRange{0, total / 2},
                                    FadeCurve::EqualPower, target));
    CHECK(pipeline.lastSpliceSamples() == plan.splice.length());
}
