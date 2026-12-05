#include <dsp_core/TimelineMapping.h>

#include <algorithm>
#include <cmath>

namespace stem_editor {
namespace {

double clampd(double value, double low, double high) noexcept {
    return value < low ? low : (value > high ? high : value);
}

} // namespace

double TimelineMapping::fitSamplesPerPixel() const noexcept {
    if (totalSamples_ <= 0 || !(viewWidth_ > 0.0)) {
        return 1.0;
    }
    return std::max(kMinSamplesPerPixel, static_cast<double>(totalSamples_) / viewWidth_);
}

void TimelineMapping::setContent(std::int64_t totalSamples, double sampleRate) {
    const bool changed = totalSamples != totalSamples_;
    totalSamples_ = std::max<std::int64_t>(0, totalSamples);
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 0.0;
    if (changed) {
        resetZoom();
    } else {
        clamp();
    }
}

void TimelineMapping::setViewWidth(double widthPixels) {
    if (!(widthPixels > 0.0)) {
        return;
    }

    const bool wasFullyOut = isFullyZoomedOut();
    const auto centreSample = viewStart_ + visibleSamples() * 0.5;

    viewWidth_ = widthPixels;

    if (wasFullyOut) {
        resetZoom();
        return;
    }

    // Keep the zoom level (samples per pixel) and the centre. The visible time span follows the
    // window width, as it does in a DAW when the user resizes an editor.
    viewStart_ = centreSample - visibleSamples() * 0.5;
    clamp();
}

double TimelineMapping::xForSample(double sample) const noexcept {
    return (sample - viewStart_) / samplesPerPixel_;
}

double TimelineMapping::sampleForX(double x) const noexcept {
    return viewStart_ + x * samplesPerPixel_;
}

void TimelineMapping::setSamplesPerPixel(double samplesPerPixel, double anchorX) {
    const auto anchorSample = sampleForX(anchorX);
    const auto fit = fitSamplesPerPixel();
    samplesPerPixel_ = clampd(samplesPerPixel, kMinSamplesPerPixel, std::max(kMinSamplesPerPixel, fit));
    viewStart_ = anchorSample - anchorX * samplesPerPixel_;
    clamp();
}

void TimelineMapping::zoomAt(double anchorX, double factor) {
    if (!(factor > 0.0)) {
        return;
    }
    setSamplesPerPixel(samplesPerPixel_ * factor, anchorX);
}

void TimelineMapping::panByPixels(double deltaPixels) {
    viewStart_ += deltaPixels * samplesPerPixel_;
    clamp();
}

void TimelineMapping::centerOnSample(double sample) {
    viewStart_ = sample - visibleSamples() * 0.5;
    clamp();
}

void TimelineMapping::resetZoom() {
    samplesPerPixel_ = fitSamplesPerPixel();
    viewStart_ = 0.0;
    clamp();
}

bool TimelineMapping::isFullyZoomedOut() const noexcept {
    return samplesPerPixel_ >= fitSamplesPerPixel() - 1e-9;
}

double TimelineMapping::zoom() const noexcept {
    const auto fit = fitSamplesPerPixel();
    if (!(samplesPerPixel_ > 0.0) || !(fit > 0.0)) {
        return 1.0;
    }
    return fit / samplesPerPixel_;
}

double TimelineMapping::visibleFraction() const noexcept {
    if (totalSamples_ <= 0) {
        return 1.0;
    }
    return clampd(visibleSamples() / static_cast<double>(totalSamples_), 0.0, 1.0);
}

double TimelineMapping::viewStartFraction() const noexcept {
    const auto span = static_cast<double>(totalSamples_) - visibleSamples();
    if (span <= 0.0) {
        return 0.0;
    }
    return clampd(viewStart_ / span, 0.0, 1.0);
}

double TimelineMapping::maxScrollSamples() const noexcept {
    return std::max(0.0, static_cast<double>(totalSamples_) - visibleSamples());
}

TimelineMapping::ScrollThumb TimelineMapping::scrollThumb(double barLeft, double barWidth,
                                                          double minThumbWidth) const noexcept {
    ScrollThumb thumb;
    if (!(barWidth > 0.0)) {
        return thumb;
    }

    const auto minimum = clampd(minThumbWidth, 0.0, barWidth);
    thumb.width = clampd(visibleFraction() * barWidth, minimum, barWidth);

    // The thumb travels only inside the track that the bar leaves free.
    const auto travel = std::max(0.0, barWidth - thumb.width);
    const auto scroll = maxScrollSamples();
    const auto norm = scroll > 0.0 ? clampd(viewStart_ / scroll, 0.0, 1.0) : 0.0;
    thumb.left = barLeft + norm * travel;
    return thumb;
}

double TimelineMapping::viewStartForThumbLeft(double thumbLeft, double barLeft, double barWidth,
                                               double minThumbWidth) const noexcept {
    const auto thumb = scrollThumb(barLeft, barWidth, minThumbWidth);
    const auto travel = std::max(0.0, barWidth - thumb.width);
    if (!(travel > 0.0)) {
        return 0.0;
    }

    const auto norm = clampd((thumbLeft - barLeft) / travel, 0.0, 1.0);
    return clampd(norm * maxScrollSamples(), 0.0, maxScrollSamples());
}

void TimelineMapping::setViewStartSamples(double startSample) noexcept {
    viewStart_ = startSample;
    clamp();
}

bool TimelineMapping::isSampleVisible(double sample) const noexcept {
    return totalSamples_ > 0 && sample >= viewStart_ && sample <= viewEndSamples();
}

void TimelineMapping::setViewFractions(double startFraction, double visibleFraction) {
    if (totalSamples_ <= 0 || !(viewWidth_ > 0.0)) {
        return;
    }

    const auto visible = clampd(visibleFraction, 1e-6, 1.0);
    const auto total = static_cast<double>(totalSamples_);
    // visible fraction f means width * spp == f * total.
    const auto spp = clampd(total * visible / viewWidth_, kMinSamplesPerPixel,
                            std::max(fitSamplesPerPixel(), kMinSamplesPerPixel));

    samplesPerPixel_ = spp;
    const auto span = total - visibleSamples();
    viewStart_ = span > 0.0 ? clampd(startFraction, 0.0, 1.0) * span : 0.0;
    clamp();
}

void TimelineMapping::clamp() noexcept {
    if (totalSamples_ <= 0) {
        samplesPerPixel_ = 1.0;
        viewStart_ = 0.0;
        return;
    }

    const auto fit = fitSamplesPerPixel();
    samplesPerPixel_ = clampd(samplesPerPixel_, kMinSamplesPerPixel, std::max(fit, kMinSamplesPerPixel));

    const auto span = static_cast<double>(totalSamples_) - visibleSamples();
    if (span <= 0.0) {
        viewStart_ = 0.0;
        return;
    }
    viewStart_ = clampd(viewStart_, 0.0, span);
}

SelectionHit hitTestSelection(double startX, double endX, double x, double tolerance) noexcept {
    if (startX > endX) {
        std::swap(startX, endX);
    }

    const auto tol = std::max(0.0, tolerance);
    const bool nearStart = std::abs(x - startX) <= tol;
    const bool nearEnd = std::abs(x - endX) <= tol;

    // A collapsed selection has both handles on the same pixel: the start handle wins.
    if (nearStart) {
        return SelectionHit::StartHandle;
    }
    if (nearEnd) {
        return SelectionHit::EndHandle;
    }
    if (x > startX && x < endX) {
        return SelectionHit::Inside;
    }
    return SelectionHit::None;
}

} // namespace stem_editor
