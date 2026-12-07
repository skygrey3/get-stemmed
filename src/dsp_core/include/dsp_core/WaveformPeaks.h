#pragma once

#include <dsp_core/AudioBlock.h>

#include <cstdint>
#include <vector>

namespace stem_editor {

struct PeakRange {
    float min = 0.0f;
    float max = 0.0f;
};

// Immutable min/max envelope of a whole clip, built once off the audio thread and then read by the
// waveform view on every repaint.
//
// Peaks are stored as a mipmap: level 0 is a bucket size chosen for the clip (a few hundred samples),
// and every further level aggregates 8 buckets of the previous one. The view picks the level that
// keeps roughly one bucket per pixel, so the envelope never turns into visible blocks when zoomed.
// A query can over-cover its range by less than one bucket of the level it reads, which is under a
// pixel at the zoom that level is used for.
class PeakCache {
public:
    static constexpr int kDefaultSamplesPerBucket = 256;
    static constexpr int kLevelDownsample = 8;
    static constexpr int kMaxLevels = 8;

    // ~16k buckets keeps the finest level fine enough that a pixel always aggregates several
    // buckets, which is what stops the envelope from wobbling with bucket phase when zoomed.
    [[nodiscard]] static int recommendedBucketSize(std::int64_t totalSamples,
                                                   int targetBuckets = 16384);

    void build(const AudioView& audio, int samplesPerBucket = kDefaultSamplesPerBucket);
    void clear() noexcept;

    [[nodiscard]] bool isEmpty() const noexcept { return levels_.empty(); }
    [[nodiscard]] int numChannels() const noexcept { return numChannels_; }
    [[nodiscard]] int samplesPerBucket() const noexcept;
    [[nodiscard]] std::int64_t totalSamples() const noexcept { return totalSamples_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }

    // Level 0 metrics (the finest level).
    [[nodiscard]] int bucketCount() const noexcept;
    [[nodiscard]] int levelCount() const noexcept { return static_cast<int>(levels_.size()); }
    [[nodiscard]] int levelSamplesPerBucket(int level) const noexcept;

    // The coarsest level whose buckets stay within ~2 pixels at `samplesPerPixel`, so the drawn
    // envelope is never quantised to more than about half a pixel.
    [[nodiscard]] int levelForSamplesPerPixel(double samplesPerPixel) const noexcept;

    // Min/max over [startSample, endSample), clamped to the content and aggregated from every
    // bucket the range touches at `level`.
    [[nodiscard]] PeakRange range(int channel, std::int64_t startSample, std::int64_t endSample,
                                  int level = 0) const;

private:
    struct Level {
        int samplesPerBucket = 1;
        std::vector<PeakRange> buckets; // channel-major
    };

    std::vector<Level> levels_;
    int numChannels_ = 0;
    std::int64_t totalSamples_ = 0;
    double sampleRate_ = 0.0;
};

} // namespace stem_editor
