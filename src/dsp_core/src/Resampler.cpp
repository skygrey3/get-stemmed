#include <dsp_core/Resampler.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace stem_editor {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kPhases = 256; // kernel table resolution, one source-sample period
constexpr double kKaiserBeta = 8.6;

double besselI0(double x) {
    // Series expansion: converges quickly for the beta values used here (|x| <= 9).
    double sum = 1.0;
    double term = 1.0;
    const double half = 0.5 * x;
    for (int k = 1; k < 64; ++k) {
        term *= (half / static_cast<double>(k)) * (half / static_cast<double>(k));
        sum += term;
        if (term < sum * 1e-17) {
            break;
        }
    }
    return sum;
}

double sinc(double x) {
    if (std::abs(x) < 1e-9) {
        return 1.0;
    }
    const double px = kPi * x;
    return std::sin(px) / px;
}

int tapsFor(ResampleQuality quality) {
    switch (quality) {
    case ResampleQuality::Fast:
        return 8;
    case ResampleQuality::Best:
        return 32;
    case ResampleQuality::Good:
    default:
        return 16;
    }
}

// One polyphase kernel table: `phases` fractional positions, `2 * halfWidth` taps each.
struct KernelTable {
    int halfWidth = 16;
    std::vector<float> weights; // [phase * (2 * halfWidth)] + (tap + halfWidth)
    std::vector<float> sums;    // weight sum at each phase, for unity DC gain

    [[nodiscard]] const float* taps(int phase) const noexcept {
        return weights.data() + static_cast<std::size_t>(phase) *
                                    static_cast<std::size_t>(2 * halfWidth);
    }
};

KernelTable buildKernel(double cutoff, int baseTaps) {
    KernelTable table;
    // Wider kernel when decimating: the cutoff drops, the transition band must stay in the source.
    table.halfWidth = std::max(1, static_cast<int>(std::ceil(static_cast<double>(baseTaps) /
                                                              std::max(cutoff, 0.05))));
    if (table.halfWidth > 96) {
        table.halfWidth = 96;
    }

    const auto taps = 2 * table.halfWidth;
    table.weights.resize(static_cast<std::size_t>(kPhases) * static_cast<std::size_t>(taps));
    table.sums.resize(kPhases);

    const double i0Beta = besselI0(kKaiserBeta);

    for (int phase = 0; phase < kPhases; ++phase) {
        const double frac = static_cast<double>(phase) / kPhases;
        double sum = 0.0;
        for (int tap = 0; tap < taps; ++tap) {
            const int offset = tap - table.halfWidth + 1; // covers [t - halfWidth + 1 .. t + halfWidth]
            const double distance = static_cast<double>(offset) - frac;
            const double x = distance / table.halfWidth;
            double w = 0.0;
            if (std::abs(x) < 1.0) {
                const double window =
                    besselI0(kKaiserBeta * std::sqrt(std::max(0.0, 1.0 - x * x))) / i0Beta;
                w = cutoff * sinc(cutoff * distance) * window;
            }
            table.weights[static_cast<std::size_t>(phase) * static_cast<std::size_t>(taps) +
                          static_cast<std::size_t>(tap)] = static_cast<float>(w);
            sum += w;
        }
        table.sums[static_cast<std::size_t>(phase)] = static_cast<float>(sum);
    }

    return table;
}

} // namespace

std::int64_t resampledLength(std::int64_t sourceSamples, double sourceRate,
                             double targetRate) noexcept {
    if (sourceSamples <= 0 || !(sourceRate > 0.0) || !(targetRate > 0.0)) {
        return 0;
    }
    const double ratio = targetRate / sourceRate;
    const auto length = std::llround(static_cast<double>(sourceSamples) * ratio);
    return length > 0 ? static_cast<std::int64_t>(length) : 0;
}

bool resample(const AudioView& input, double targetRate, AudioBuffer& out,
              ResampleQuality quality) {
    out = {};

    if (!input.isValid() || input.numSamples <= 0 || !(targetRate > 0.0)) {
        return false;
    }

    const auto outputLength = resampledLength(input.numSamples, input.sampleRate, targetRate);
    if (outputLength <= 0) {
        return false;
    }

    out.resize(input.numChannels, outputLength, targetRate);

    if (std::abs(targetRate - input.sampleRate) < 1e-9) {
        for (int c = 0; c < input.numChannels; ++c) {
            std::copy_n(input.channels[c], static_cast<std::size_t>(input.numSamples),
                        out.channelData(c));
        }
        return true;
    }

    const double step = input.sampleRate / targetRate;
    const double cutoff = std::min(1.0, 1.0 / step); // relative to the source Nyquist
    const auto table = buildKernel(cutoff, tapsFor(quality));
    const auto taps = 2 * table.halfWidth;

    std::vector<float> accum(static_cast<std::size_t>(input.numChannels));

    const auto last = input.numSamples - 1;

    for (std::int64_t n = 0; n < outputLength; ++n) {
        const double position = static_cast<double>(n) * step;
        const auto base = static_cast<std::int64_t>(std::floor(position));
        const double frac = position - static_cast<double>(base);
        int phase = static_cast<int>(frac * kPhases);
        if (phase < 0) {
            phase = 0;
        } else if (phase >= kPhases) {
            phase = kPhases - 1;
        }

        const auto* kernel = table.taps(phase);
        // Normalising by the full kernel sum (rather than the surviving taps) keeps unity DC gain
        // while the zero padding at the file edges fades the output in, instead of boosting it.
        const float scale = 1.0f / std::max(table.sums[static_cast<std::size_t>(phase)], 1e-6f);

        for (int c = 0; c < input.numChannels; ++c) {
            accum[static_cast<std::size_t>(c)] = 0.0f;
        }

        for (int tap = 0; tap < taps; ++tap) {
            const auto sourceIndex = base + (tap - table.halfWidth + 1);
            if (sourceIndex < 0 || sourceIndex > last) {
                continue;
            }
            const float w = kernel[tap];
            for (int c = 0; c < input.numChannels; ++c) {
                accum[static_cast<std::size_t>(c)] += w * input.channels[c][sourceIndex];
            }
        }

        for (int c = 0; c < input.numChannels; ++c) {
            out.channelData(c)[n] = accum[static_cast<std::size_t>(c)] * scale;
        }
    }

    return true;
}

} // namespace stem_editor
