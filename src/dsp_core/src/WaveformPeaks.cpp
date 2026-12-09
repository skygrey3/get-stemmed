#include <dsp_core/WaveformPeaks.h>

#include <algorithm>
#include <cstddef>

namespace get_stemmed {
namespace {

std::size_t bucketsFor(std::int64_t totalSamples, int samplesPerBucket) {
    return static_cast<std::size_t>((totalSamples + samplesPerBucket - 1) / samplesPerBucket);
}

} // namespace

int PeakCache::recommendedBucketSize(std::int64_t totalSamples, int targetBuckets) {
    if (totalSamples <= 0 || targetBuckets <= 0) {
        return kDefaultSamplesPerBucket;
    }

    auto bucket = static_cast<int>(std::max<std::int64_t>(
        16, (totalSamples + static_cast<std::int64_t>(targetBuckets) - 1) /
                static_cast<std::int64_t>(targetBuckets)));

    // Round up to a power of two so the view's hot paint loop divides cheaply.
    int power = 16;
    while (power < bucket && power < (1 << 20)) {
        power <<= 1;
    }
    return std::min(power, 1 << 20);
}

int PeakCache::samplesPerBucket() const noexcept {
    return levels_.empty() ? kDefaultSamplesPerBucket : levels_.front().samplesPerBucket;
}

int PeakCache::levelSamplesPerBucket(int level) const noexcept {
    if (level < 0 || level >= levelCount()) {
        return 0;
    }
    return levels_[static_cast<std::size_t>(level)].samplesPerBucket;
}

int PeakCache::bucketCount() const noexcept {
    if (levels_.empty() || numChannels_ <= 0) {
        return 0;
    }
    const auto& finest = levels_.front();
    return static_cast<int>(finest.buckets.size() / static_cast<std::size_t>(numChannels_));
}

void PeakCache::build(const AudioView& audio, int samplesPerBucket) {
    clear();

    if (!audio.isValid() || audio.numSamples <= 0 || audio.numChannels <= 0) {
        return;
    }

    numChannels_ = audio.numChannels;
    totalSamples_ = audio.numSamples;
    sampleRate_ = audio.sampleRate;

    Level base;
    base.samplesPerBucket = std::max(1, samplesPerBucket);
    const auto perChannel = bucketsFor(totalSamples_, base.samplesPerBucket);

    // Seed each bucket with the first sample it covers, so a silent clip reports 0/0 rather than an
    // inverted min/max pair.
    base.buckets.assign(perChannel * static_cast<std::size_t>(numChannels_), PeakRange{});
    for (int c = 0; c < numChannels_; ++c) {
        auto* channel = base.buckets.data() + static_cast<std::size_t>(c) * perChannel;
        for (std::size_t bucket = 0; bucket < perChannel; ++bucket) {
            const auto index = std::min(static_cast<std::int64_t>(bucket) * base.samplesPerBucket,
                                        totalSamples_ - 1);
            const auto value = audio.channels[c][index];
            channel[bucket] = PeakRange{value, value};
        }
    }

    for (std::int64_t i = 0; i < totalSamples_; ++i) {
        const auto bucket = static_cast<std::size_t>(i / base.samplesPerBucket);
        for (int c = 0; c < numChannels_; ++c) {
            auto& entry = base.buckets[static_cast<std::size_t>(c) * perChannel + bucket];
            const auto value = audio.channels[c][i];
            entry.min = std::min(entry.min, value);
            entry.max = std::max(entry.max, value);
        }
    }

    levels_.push_back(std::move(base));

    // Mipmaps: each level groups kLevelDownsample buckets of the previous level. The loop stops when a
    // level gets too few buckets, or when one bucket covers the whole clip.
    while (levels_.size() < static_cast<std::size_t>(kMaxLevels)) {
        const auto& previous = levels_.back();
        const auto previousPerChannel =
            previous.buckets.size() / static_cast<std::size_t>(numChannels_);
        if (previousPerChannel <= static_cast<std::size_t>(kLevelDownsample)) {
            break;
        }

        Level next;
        next.samplesPerBucket = previous.samplesPerBucket * kLevelDownsample;
        const auto nextPerChannel = bucketsFor(totalSamples_, next.samplesPerBucket);
        next.buckets.assign(nextPerChannel * static_cast<std::size_t>(numChannels_), PeakRange{});

        for (int c = 0; c < numChannels_; ++c) {
            const auto* from =
                previous.buckets.data() + static_cast<std::size_t>(c) * previousPerChannel;
            auto* to = next.buckets.data() + static_cast<std::size_t>(c) * nextPerChannel;
            for (std::size_t bucket = 0; bucket < nextPerChannel; ++bucket) {
                const auto first = bucket * static_cast<std::size_t>(kLevelDownsample);
                const auto last = std::min(first + static_cast<std::size_t>(kLevelDownsample),
                                           previousPerChannel);
                to[bucket] = from[std::min(first, previousPerChannel - 1)];
                for (auto i = first; i < last; ++i) {
                    to[bucket].min = std::min(to[bucket].min, from[i].min);
                    to[bucket].max = std::max(to[bucket].max, from[i].max);
                }
            }
        }

        levels_.push_back(std::move(next));
    }
}

void PeakCache::clear() noexcept {
    levels_.clear();
    levels_.shrink_to_fit();
    numChannels_ = 0;
    totalSamples_ = 0;
    sampleRate_ = 0.0;
}

int PeakCache::levelForSamplesPerPixel(double samplesPerPixel) const noexcept {
    if (levels_.empty()) {
        return 0;
    }

    // At most a quarter of a pixel per bucket: at least ~4 buckets per pixel, so the drawn
    // envelope never wobbles with the bucket phase.
    const auto budget = std::max(1.0, samplesPerPixel * 0.25);
    int chosen = 0;
    for (int level = 0; level < levelCount(); ++level) {
        if (static_cast<double>(levelSamplesPerBucket(level)) <= budget) {
            chosen = level;
        } else {
            break;
        }
    }
    return chosen;
}

PeakRange PeakCache::range(int channel, std::int64_t startSample, std::int64_t endSample,
                           int level) const {
    if (levels_.empty() || channel < 0 || channel >= numChannels_ || totalSamples_ <= 0) {
        return {};
    }

    const auto& data = levels_[static_cast<std::size_t>(std::clamp(level, 0, levelCount() - 1))];
    if (data.buckets.empty()) {
        return {};
    }

    const auto start = std::clamp<std::int64_t>(startSample, 0, totalSamples_);
    const auto end = std::clamp<std::int64_t>(endSample, 0, totalSamples_);
    if (end <= start) {
        return {};
    }

    const auto perChannel = data.buckets.size() / static_cast<std::size_t>(numChannels_);
    const auto* channelBuckets =
        data.buckets.data() + static_cast<std::size_t>(channel) * perChannel;

    const auto first = static_cast<std::size_t>(start / data.samplesPerBucket);
    const auto last = static_cast<std::size_t>((end - 1) / data.samplesPerBucket);

    PeakRange result{channelBuckets[first].min, channelBuckets[first].max};
    for (auto bucket = first + 1; bucket <= last && bucket < perChannel; ++bucket) {
        result.min = std::min(result.min, channelBuckets[bucket].min);
        result.max = std::max(result.max, channelBuckets[bucket].max);
    }
    return result;
}

} // namespace get_stemmed
