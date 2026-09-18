#include "TestAudio.h"

#include <catch2/catch_test_macros.hpp>

#include <dsp_core/Crossfade.h>

#include <cmath>
#include <cstdint>
#include <vector>

using stem_editor::FadeCurve;
using stem_editor::fadeGainIn;
using stem_editor::fadeGainOut;
using stem_editor::fadeLengthFor;
using stem_editor::buildFadeTable;

TEST_CASE("fadeLengthFor is 20 ms rounded at the common rates", "[crossfade]") {
    CHECK(fadeLengthFor(44100.0, 0.02) == 882);
    CHECK(fadeLengthFor(48000.0, 0.02) == 960);
    CHECK(fadeLengthFor(96000.0, 0.02) == 1920);
    CHECK(fadeLengthFor(44100.0, 1.0) == 44100);

    CHECK(fadeLengthFor(0.0, 0.02) == 0);
    CHECK(fadeLengthFor(-48000.0, 0.02) == 0);
    CHECK(fadeLengthFor(48000.0, 0.0) == 0);
    CHECK(fadeLengthFor(48000.0, -1.0) == 0);
}

TEST_CASE("fade gains hit their endpoints exactly", "[crossfade]") {
    for (const auto curve : {FadeCurve::EqualPower, FadeCurve::ConstantGain}) {
        CHECK(fadeGainIn(curve, 0.0) == 0.0f);
        CHECK(fadeGainIn(curve, 1.0) == 1.0f);
        CHECK(fadeGainOut(curve, 0.0) == 1.0f);
        CHECK(fadeGainOut(curve, 1.0) == 0.0f);

        // Out-of-range positions clamp instead of running off the curve.
        CHECK(fadeGainIn(curve, -2.0) == 0.0f);
        CHECK(fadeGainIn(curve, 5.0) == 1.0f);
    }
}

TEST_CASE("EqualPower keeps constant power across the fade", "[crossfade]") {
    for (int i = 0; i <= 1000; ++i) {
        const double t = static_cast<double>(i) / 1000.0;
        const auto in = static_cast<double>(fadeGainIn(FadeCurve::EqualPower, t));
        const auto out = static_cast<double>(fadeGainOut(FadeCurve::EqualPower, t));
        CHECK(std::abs(in * in + out * out - 1.0) < 1e-6);
    }
}

TEST_CASE("ConstantGain sums to unity across the fade", "[crossfade]") {
    for (int i = 0; i <= 1000; ++i) {
        const double t = static_cast<double>(i) / 1000.0;
        const auto in = static_cast<double>(fadeGainIn(FadeCurve::ConstantGain, t));
        const auto out = static_cast<double>(fadeGainOut(FadeCurve::ConstantGain, t));
        CHECK(std::abs(in + out - 1.0) < 1e-7);
    }
}

TEST_CASE("buildFadeTable is monotonic and starts inside the window", "[crossfade]") {
    const std::int64_t length = 882;
    std::vector<float> inGains(static_cast<std::size_t>(length));
    std::vector<float> outGains(static_cast<std::size_t>(length));
    buildFadeTable(FadeCurve::EqualPower, length, inGains.data(), outGains.data());

    for (std::int64_t i = 1; i < length; ++i) {
        REQUIRE(inGains[static_cast<std::size_t>(i)] > inGains[static_cast<std::size_t>(i - 1)]);
        REQUIRE(outGains[static_cast<std::size_t>(i)] < outGains[static_cast<std::size_t>(i - 1)]);
    }

    // Bin centres, so the first incoming gain is a half step above zero: no hard sample jump.
    CHECK(inGains.front() > 0.0f);
    CHECK(inGains.front() < 0.01f);
    CHECK(outGains.back() > 0.0f);
    CHECK(outGains.back() < 0.01f);
}
