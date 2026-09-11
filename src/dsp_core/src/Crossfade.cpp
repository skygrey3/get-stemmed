#include <dsp_core/Crossfade.h>

#include <algorithm>
#include <cmath>

namespace stem_editor {
namespace {

constexpr double kPi = 3.14159265358979323846;

} // namespace

std::int64_t fadeLengthFor(double sampleRate, double fadeSeconds) noexcept {
    if (!(sampleRate > 0.0) || !(fadeSeconds > 0.0)) {
        return 0;
    }

    const auto samples = std::llround(sampleRate * fadeSeconds);
    return samples > 0 ? static_cast<std::int64_t>(samples) : 0;
}

float fadeGainIn(FadeCurve curve, double t) noexcept {
    // Snap the endpoints: the last fade sample must replace the old audio exactly.
    if (t <= 0.0) {
        return 0.0f;
    }
    if (t >= 1.0) {
        return 1.0f;
    }

    if (curve == FadeCurve::EqualPower) {
        return static_cast<float>(std::sin(0.5 * kPi * t));
    }
    return static_cast<float>(t);
}

float fadeGainOut(FadeCurve curve, double t) noexcept {
    if (t <= 0.0) {
        return 1.0f;
    }
    if (t >= 1.0) {
        return 0.0f;
    }

    if (curve == FadeCurve::EqualPower) {
        return static_cast<float>(std::cos(0.5 * kPi * t));
    }
    return static_cast<float>(1.0 - t);
}

void buildFadeTable(FadeCurve curve, std::int64_t length, float* inGains, float* outGains) noexcept {
    if (inGains == nullptr || outGains == nullptr || length <= 0) {
        return;
    }

    for (std::int64_t i = 0; i < length; ++i) {
        const auto t = (static_cast<double>(i) + 0.5) / static_cast<double>(length);
        inGains[i] = fadeGainIn(curve, t);
        outGains[i] = fadeGainOut(curve, t);
    }
}

} // namespace stem_editor
