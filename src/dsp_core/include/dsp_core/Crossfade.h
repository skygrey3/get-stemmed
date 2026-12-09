#pragma once

#include <cstdint>

namespace get_stemmed {

// EqualPower: sin/cos quarter-period takes, so g_in^2 + g_out^2 == 1 (constant power when the two
// signals are uncorrelated). This is the default splice curve.
// ConstantGain: linear g_in = t, g_out = 1 - t, so g_in + g_out == 1: used when the two signals are
// correlated (e.g. instrumental = mix - vocals), where it preserves the amplitude and lets an
// identity splice null.
enum class FadeCurve { EqualPower, ConstantGain };

// Length of a fade window in samples, rounded, never negative.
[[nodiscard]] std::int64_t fadeLengthFor(double sampleRate, double fadeSeconds) noexcept;

// Gains for a fade position t in [0, 1]: fadeGainIn rises 0 -> 1, fadeGainOut falls 1 -> 0.
[[nodiscard]] float fadeGainIn(FadeCurve curve, double t) noexcept;
[[nodiscard]] float fadeGainOut(FadeCurve curve, double t) noexcept;

// Fills `length` entries of both tables, sampled at bin centres so the first and last bins are
// half a step inside the window (no hard 1-sample jump at the splice edge).
void buildFadeTable(FadeCurve curve, std::int64_t length, float* inGains, float* outGains) noexcept;

} // namespace get_stemmed
