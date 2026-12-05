#pragma once

#include <cstdint>

namespace stem_editor {

// Pixel <-> sample mapping for a zoomable, pannable waveform view. Pure math with no JUCE, so the
// headless tests pin down the behaviour the editor relies on: zooming keeps the sample under the
// cursor, panning and scrollbar moves stay inside the clip, and the deepest zoom is bounded.
class TimelineMapping {
public:
    static constexpr double kMinSamplesPerPixel = 1.0 / 64.0; // 64 pixels per sample at the deepest zoom

    void setContent(std::int64_t totalSamples, double sampleRate);
    void setViewWidth(double widthPixels);

    [[nodiscard]] std::int64_t totalSamples() const noexcept { return totalSamples_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] double viewWidth() const noexcept { return viewWidth_; }
    [[nodiscard]] double samplesPerPixel() const noexcept { return samplesPerPixel_; }
    [[nodiscard]] double viewStartSamples() const noexcept { return viewStart_; }
    [[nodiscard]] double viewEndSamples() const noexcept { return viewStart_ + viewWidth_ * samplesPerPixel_; }
    [[nodiscard]] double visibleSamples() const noexcept { return viewWidth_ * samplesPerPixel_; }

    [[nodiscard]] double xForSample(double sample) const noexcept;
    [[nodiscard]] double sampleForX(double x) const noexcept;

    // factor > 1 zooms out, < 1 zooms in. The sample under `anchorX` stays under `anchorX`.
    void zoomAt(double anchorX, double factor);
    void setSamplesPerPixel(double samplesPerPixel, double anchorX);
    void panByPixels(double deltaPixels);
    void centerOnSample(double sample);
    void resetZoom();

    [[nodiscard]] bool isFullyZoomedOut() const noexcept;
    [[nodiscard]] double zoom() const noexcept; // 1.0 = the whole clip fits, > 1 = zoomed in

    [[nodiscard]] double visibleFraction() const noexcept;
    [[nodiscard]] double viewStartFraction() const noexcept;
    void setViewFractions(double startFraction, double visibleFraction);

    // Overview scrollbar geometry. The thumb never leaves the bar. It keeps at least
    // `minThumbWidth` pixels and never grows past `barWidth`.
    struct ScrollThumb {
        double left = 0.0;
        double width = 0.0;
    };

    [[nodiscard]] ScrollThumb scrollThumb(double barLeft, double barWidth,
                                          double minThumbWidth) const noexcept;

    // Inverse of scrollThumb: the view start that puts the thumb left edge at `thumbLeft`.
    [[nodiscard]] double viewStartForThumbLeft(double thumbLeft, double barLeft, double barWidth,
                                               double minThumbWidth) const noexcept;

    void setViewStartSamples(double startSample) noexcept;

    // True when `sample` lies inside the visible span. The view draws the playhead line only then.
    [[nodiscard]] bool isSampleVisible(double sample) const noexcept;

    void clamp() noexcept;

private:
    [[nodiscard]] double fitSamplesPerPixel() const noexcept;
    [[nodiscard]] double maxScrollSamples() const noexcept;

    std::int64_t totalSamples_ = 0;
    double sampleRate_ = 0.0;
    double viewWidth_ = 1.0;
    double samplesPerPixel_ = 1.0;
    double viewStart_ = 0.0;
};

// Which part of a selection the pointer is over. The view uses it to pick the drag cursor and the
// gesture (resize an edge or start a new range). All arguments are in pixels.
enum class SelectionHit {
    None,
    StartHandle,
    EndHandle,
    Inside,
};

[[nodiscard]] SelectionHit hitTestSelection(double startX, double endX, double x,
                                            double tolerance) noexcept;

} // namespace stem_editor
