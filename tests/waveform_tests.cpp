#include "TestAudio.h"

#include <catch2/catch_test_macros.hpp>

#include <dsp_core/TimelineMapping.h>
#include <dsp_core/WaveformPeaks.h>

#include <cmath>
#include <cstdint>

using namespace get_stemmed;

namespace {

TimelineMapping makeMapping(std::int64_t totalSamples = 48000 * 10, double width = 1000.0) {
    TimelineMapping mapping;
    mapping.setContent(totalSamples, 48000.0);
    mapping.setViewWidth(width);
    return mapping;
}

} // namespace

TEST_CASE("TimelineMapping fits the whole clip and maps pixels to samples", "[dsp][waveform]") {
    auto mapping = makeMapping();

    CHECK(mapping.isFullyZoomedOut());
    CHECK(mapping.samplesPerPixel() == 480.0);
    CHECK(mapping.viewStartSamples() == 0.0);
    CHECK(mapping.xForSample(0.0) == 0.0);
    CHECK(mapping.xForSample(480000.0) == 1000.0);
    CHECK(mapping.sampleForX(500.0) == 240000.0);
    CHECK(mapping.visibleSamples() == 480000.0);
    CHECK(mapping.zoom() == 1.0);
    CHECK(mapping.visibleFraction() == 1.0);
    CHECK(mapping.viewStartFraction() == 0.0);
}

TEST_CASE("TimelineMapping keeps the sample under the cursor while zooming", "[dsp][waveform]") {
    auto mapping = makeMapping();

    const double anchorX = 250.0;
    const auto anchorSample = mapping.sampleForX(anchorX);

    mapping.zoomAt(anchorX, 0.5); // 2x in

    CHECK(mapping.samplesPerPixel() == 240.0);
    CHECK(std::abs(mapping.sampleForX(anchorX) - anchorSample) < 749.0);
    CHECK(mapping.zoom() == 2.0);
    CHECK_FALSE(mapping.isFullyZoomedOut());

    const auto before = mapping.sampleForX(anchorX);
    mapping.zoomAt(anchorX, 2.0); // back out
    CHECK(mapping.samplesPerPixel() == 480.0);
    CHECK(std::abs(mapping.sampleForX(anchorX) - before) < 1500.0);
}

TEST_CASE("TimelineMapping clamps the deepest zoom and the outermost zoom", "[dsp][waveform]") {
    auto mapping = makeMapping();

    for (int i = 0; i < 60; ++i) {
        mapping.zoomAt(500.0, 0.5);
    }
    CHECK(mapping.samplesPerPixel() == TimelineMapping::kMinSamplesPerPixel);

    for (int i = 0; i < 60; ++i) {
        mapping.zoomAt(500.0, 2.0);
    }
    CHECK(mapping.isFullyZoomedOut());
    CHECK(mapping.viewStartSamples() == 0.0);
    CHECK(mapping.samplesPerPixel() == 480.0);
}

TEST_CASE("TimelineMapping panning stops at both ends of the clip", "[dsp][waveform]") {
    auto mapping = makeMapping();
    mapping.zoomAt(500.0, 0.25);

    CHECK_FALSE(mapping.isFullyZoomedOut());

    mapping.panByPixels(-1.0e9);
    CHECK(mapping.viewStartSamples() == 0.0);

    mapping.panByPixels(1.0e9);
    const auto expected = 480000.0 - mapping.visibleSamples();
    CHECK(std::abs(mapping.viewStartSamples() - expected) < 1e-6);
    CHECK(mapping.viewEndSamples() <= 480000.0 + 1e-6);
}

TEST_CASE("TimelineMapping scrollbar fractions round-trip", "[dsp][waveform]") {
    auto mapping = makeMapping();

    mapping.setViewFractions(0.25, 0.5);

    CHECK(std::abs(mapping.visibleFraction() - 0.5) < 1e-9);
    CHECK(std::abs(mapping.viewStartFraction() - 0.25) < 1e-9);
    CHECK(std::abs(mapping.zoom() - 2.0) < 1e-9);

    mapping.setViewFractions(0.0, 1.0);
    CHECK(mapping.isFullyZoomedOut());
}

TEST_CASE("TimelineMapping keeps the zoom level and centre across a resize", "[dsp][waveform]") {
    auto mapping = makeMapping();
    mapping.zoomAt(500.0, 0.5);

    const auto centreBefore = mapping.viewStartSamples() + mapping.visibleSamples() * 0.5;
    const auto sppBefore = mapping.samplesPerPixel();

    mapping.setViewWidth(500.0);

    const auto centreAfter = mapping.viewStartSamples() + mapping.visibleSamples() * 0.5;
    CHECK(std::abs(mapping.samplesPerPixel() - sppBefore) < 1e-9);
    CHECK(std::abs(centreAfter - centreBefore) < 1.0);
    // The visible span follows the window width, so the zoom ratio doubles.
    CHECK(std::abs(mapping.zoom() - 4.0) < 1e-9);

    mapping.resetZoom();
    CHECK(mapping.isFullyZoomedOut());
    CHECK(mapping.samplesPerPixel() == 960.0);
}

TEST_CASE("TimelineMapping copes with empty content", "[dsp][waveform]") {
    TimelineMapping mapping;
    mapping.setViewWidth(800.0);
    mapping.setContent(0, 0.0);

    CHECK(mapping.samplesPerPixel() == 1.0);
    CHECK(mapping.viewStartSamples() == 0.0);
    CHECK(mapping.visibleFraction() == 1.0);
    CHECK(mapping.viewStartFraction() == 0.0);

    mapping.panByPixels(100.0);
    mapping.zoomAt(10.0, 0.5);
    CHECK(mapping.viewStartSamples() == 0.0);
}

TEST_CASE("hitTestSelection distinguishes handles, body and outside", "[dsp][waveform]") {
    CHECK(hitTestSelection(100.0, 300.0, 102.0, 5.0) == SelectionHit::StartHandle);
    CHECK(hitTestSelection(100.0, 300.0, 95.0, 5.0) == SelectionHit::StartHandle);
    CHECK(hitTestSelection(100.0, 300.0, 298.0, 5.0) == SelectionHit::EndHandle);
    CHECK(hitTestSelection(100.0, 300.0, 200.0, 5.0) == SelectionHit::Inside);
    CHECK(hitTestSelection(100.0, 300.0, 50.0, 5.0) == SelectionHit::None);
    CHECK(hitTestSelection(100.0, 300.0, 500.0, 5.0) == SelectionHit::None);

    // A reversed range is normalised, and a collapsed one reports its start handle.
    CHECK(hitTestSelection(300.0, 100.0, 150.0, 5.0) == SelectionHit::Inside);
    CHECK(hitTestSelection(300.0, 100.0, 98.0, 5.0) == SelectionHit::StartHandle);
    CHECK(hitTestSelection(300.0, 100.0, 298.0, 5.0) == SelectionHit::EndHandle);
    CHECK(hitTestSelection(100.0, 100.0, 100.0, 5.0) == SelectionHit::StartHandle);
    CHECK(hitTestSelection(100.0, 100.0, 120.0, 5.0) == SelectionHit::None);
}

TEST_CASE("PeakCache reports per-bucket min and max", "[dsp][waveform]") {
    // A ramp: sample i = i, so every bucket's range is exactly its sample range.
    AudioBuffer audio(1, 1024, 48000.0);
    for (std::int64_t i = 0; i < 1024; ++i) {
        audio.channelData(0)[i] = static_cast<float>(i);
    }

    PeakCache cache;
    cache.build(audio.view(), 64);

    REQUIRE_FALSE(cache.isEmpty());
    CHECK(cache.numChannels() == 1);
    CHECK(cache.totalSamples() == 1024);
    CHECK(cache.samplesPerBucket() == 64);
    CHECK(cache.bucketCount() == 16);

    const auto first = cache.range(0, 0, 64);
    CHECK(first.min == 0.0f);
    CHECK(first.max == 63.0f);

    const auto second = cache.range(0, 64, 128);
    CHECK(second.min == 64.0f);
    CHECK(second.max == 127.0f);

    const auto spanning = cache.range(0, 0, 128);
    CHECK(spanning.min == 0.0f);
    CHECK(spanning.max == 127.0f);

    const auto clamped = cache.range(0, 1000, 99999);
    CHECK(clamped.min == 960.0f);
    CHECK(clamped.max == 1023.0f);

    CHECK(cache.range(0, 50, 50).min == 0.0f);
    CHECK(cache.range(0, 5000, 6000).max == 0.0f);
    CHECK(cache.range(3, 0, 64).max == 0.0f);
}

TEST_CASE("PeakCache builds mip levels that agree with the finest level", "[dsp][waveform]") {
    AudioBuffer audio(1, 1024, 48000.0);
    for (std::int64_t i = 0; i < 1024; ++i) {
        audio.channelData(0)[i] = static_cast<float>(i);
    }

    PeakCache cache;
    cache.build(audio.view(), 64);

    REQUIRE(cache.levelCount() == 2);
    CHECK(cache.levelSamplesPerBucket(0) == 64);
    CHECK(cache.levelSamplesPerBucket(1) == 512);

    const auto coarse = cache.range(0, 0, 512, 1);
    CHECK(coarse.min == 0.0f);
    CHECK(coarse.max == 511.0f);

    // The level chooser never picks a bucket coarser than ~4 buckets per pixel.
    CHECK(cache.levelForSamplesPerPixel(1.0) == 0);
    CHECK(cache.levelForSamplesPerPixel(32.0) == 0);
    CHECK(cache.levelForSamplesPerPixel(1024.0) == 0);
    CHECK(cache.levelForSamplesPerPixel(4096.0) == 1);
    CHECK(cache.levelForSamplesPerPixel(1.0e9) == 1);
}

TEST_CASE("PeakCache mip levels stay bounded on a long clip", "[dsp][waveform]") {
    const auto samples = 48000LL * 60 * 5; // five minutes
    AudioBuffer audio(2, samples, 48000.0);
    for (int c = 0; c < 2; ++c) {
        for (std::int64_t i = 0; i < samples; ++i) {
            audio.channelData(c)[i] = 0.5f;
        }
    }

    PeakCache cache;
    cache.build(audio.view(), PeakCache::recommendedBucketSize(samples));

    CHECK(cache.levelCount() >= 2);
    CHECK(cache.levelCount() <= PeakCache::kMaxLevels);

    // The coarsest level keeps the clip's extent in a handful of buckets.
    const auto coarsest = cache.levelCount() - 1;
    CHECK(cache.levelSamplesPerBucket(coarsest) * 8 >= samples);

    const auto whole = cache.range(0, 0, samples, coarsest);
    CHECK(whole.min == 0.5f);
    CHECK(whole.max == 0.5f);
}

TEST_CASE("PeakCache keeps channels independent and handles negative peaks", "[dsp][waveform]") {
    AudioBuffer audio(2, 256, 44100.0);
    for (std::int64_t i = 0; i < 256; ++i) {
        audio.channelData(0)[i] = 0.5f;
        audio.channelData(1)[i] = -0.25f - static_cast<float>(i) * 0.001f;
    }

    PeakCache cache;
    cache.build(audio.view(), 128);
    CHECK(cache.bucketCount() == 2);

    const auto left = cache.range(0, 0, 128);
    CHECK(left.min == 0.5f);
    CHECK(left.max == 0.5f);

    const auto right = cache.range(1, 0, 128);
    CHECK(right.min < right.max);
    CHECK(right.min <= -0.25f);
    CHECK(right.max >= -0.25f);
}

TEST_CASE("PeakCache recommends a bounded bucket size", "[dsp][waveform]") {
    CHECK(PeakCache::recommendedBucketSize(0) == PeakCache::kDefaultSamplesPerBucket);
    CHECK(PeakCache::recommendedBucketSize(1000, 4096) == 16);
    CHECK(PeakCache::recommendedBucketSize(480000, 4096) == 128);
    CHECK(PeakCache::recommendedBucketSize(48000 * 60 * 5, 4096) == 4096);
    CHECK(PeakCache::recommendedBucketSize(1 << 30, 4096) <= (1 << 20));
}

TEST_CASE("PeakCache ignores invalid audio", "[dsp][waveform]") {
    PeakCache cache;
    AudioView empty;
    cache.build(empty);
    CHECK(cache.isEmpty());
    CHECK(cache.bucketCount() == 0);
    CHECK(cache.range(0, 0, 100).max == 0.0f);
}

TEST_CASE("Overview thumb stays inside the bar at every zoom level", "[dsp][waveform]") {
    constexpr double barLeft = 40.0;
    constexpr double barWidth = 900.0;
    constexpr double minThumb = 10.0;
    constexpr double tolerance = 1e-9;

    auto mapping = makeMapping(48000 * 240, barWidth); // four minutes

    const double zooms[] = {1.0, 2.0, 10.0, 100.0, 1000.0, 10000.0};
    const double starts[] = {0.0, 0.5, 1.0};

    for (double zoom : zooms) {
        for (double start : starts) {
            mapping.setViewFractions(start, 1.0 / zoom);
            const auto thumb = mapping.scrollThumb(barLeft, barWidth, minThumb);

            INFO("zoom " << zoom << ", start " << start);
            CHECK(thumb.width >= minThumb - tolerance);
            CHECK(thumb.width <= barWidth + tolerance);
            CHECK(thumb.left >= barLeft - tolerance);
            CHECK(thumb.left + thumb.width <= barLeft + barWidth + tolerance);
        }
    }

    // Over-drag past both ends at every zoom level. The drag clamps the view start, and the thumb
    // still sits fully inside the track.
    for (double zoom : zooms) {
        mapping.setViewFractions(0.5, 1.0 / zoom);
        const auto maxScroll =
            static_cast<double>(mapping.totalSamples()) - mapping.visibleSamples();

        const auto low =
            mapping.viewStartForThumbLeft(barLeft - 500.0, barLeft, barWidth, minThumb);
        CHECK(low == 0.0);

        const auto high =
            mapping.viewStartForThumbLeft(barLeft + barWidth + 500.0, barLeft, barWidth, minThumb);
        CHECK(std::abs(high - maxScroll) < 1e-6);

        for (double dragged : {low, high}) {
            mapping.setViewStartSamples(dragged);
            const auto thumb = mapping.scrollThumb(barLeft, barWidth, minThumb);

            INFO("over-drag at zoom " << zoom);
            CHECK(thumb.left >= barLeft - tolerance);
            CHECK(thumb.left + thumb.width <= barLeft + barWidth + tolerance);
            CHECK(thumb.width >= minThumb - tolerance);
        }
    }
}

TEST_CASE("Overview drag clamps past both ends", "[dsp][waveform]") {
    constexpr double barLeft = 40.0;
    constexpr double barWidth = 900.0;
    constexpr double minThumb = 10.0;

    auto mapping = makeMapping(48000 * 240, barWidth);
    mapping.setViewFractions(0.5, 0.001); // deepest zoom the bar can show

    const auto maxScroll =
        static_cast<double>(mapping.totalSamples()) - mapping.visibleSamples();

    const auto draggedLeft =
        mapping.viewStartForThumbLeft(barLeft - 400.0, barLeft, barWidth, minThumb);
    CHECK(draggedLeft == 0.0);

    const auto draggedRight =
        mapping.viewStartForThumbLeft(barLeft + barWidth + 400.0, barLeft, barWidth, minThumb);
    CHECK(std::abs(draggedRight - maxScroll) < 1e-6);

    // Apply the over-dragged value. The thumb still sits fully inside the track.
    mapping.setViewStartSamples(draggedRight);
    const auto thumb = mapping.scrollThumb(barLeft, barWidth, minThumb);
    CHECK(thumb.left >= barLeft);
    CHECK(thumb.left + thumb.width <= barLeft + barWidth);
    CHECK(thumb.width >= minThumb);
    CHECK(std::abs(mapping.viewStartSamples() - maxScroll) < 1e-6);
}

TEST_CASE("The playhead hides when its sample leaves the visible span", "[dsp][waveform]") {
    auto mapping = makeMapping();
    mapping.setViewFractions(0.5, 0.1); // 10x zoom, scrolled to the middle

    CHECK(mapping.isSampleVisible(mapping.viewStartSamples() + 1.0));
    CHECK(mapping.isSampleVisible(mapping.viewEndSamples() - 1.0));

    const auto before = mapping.viewStartSamples() - 1000.0;
    const auto after = mapping.viewEndSamples() + 1000.0;
    CHECK_FALSE(mapping.isSampleVisible(before));
    CHECK_FALSE(mapping.isSampleVisible(after));

    // Without a plot clip, both samples would map into the legend gutter on the left.
    CHECK(mapping.xForSample(before) < 0.0);
    CHECK(mapping.xForSample(after) > mapping.viewWidth());
}
