#include "WaveformView.h"

#include "StemEditorTheme.h"

#include <algorithm>
#include <cmath>

using namespace stem_editor;

namespace {

constexpr int kOverviewHeight = 18;
constexpr int kMaxChannelHeight = 150;
constexpr int kHandleTolerance = 6;
constexpr double kMinSelectionPixels = 1.0;
constexpr double kMinThumbWidth = 10.0;

juce::String secondsLabel(std::int64_t samples, double rate) {
    if (!(rate > 0.0)) {
        return {};
    }
    return juce::String(static_cast<double>(samples) / rate, 3) + " s";
}

} // namespace

WaveformView::WaveformView() {
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setOpaque(true);
}

void WaveformView::setDocument(std::shared_ptr<const AudioBuffer> mix,
                               std::shared_ptr<const PeakCache> peaks, const juce::String& name) {
    if (lanes_.empty()) {
        lanes_.push_back(Lane{});
    }

    auto& lane = lanes_.front();
    lane.name = name.isNotEmpty() ? name : juce::String("no file");
    lane.isStem = false;
    lane.colour = stem_editor::theme::accent;

    if (lane.buffer != mix || lane.peaks != peaks) {
        lane.buffer = std::move(mix);
        bindPeaks(lane, peaks);
    }

    const auto total = lane.buffer != nullptr ? lane.buffer->numSamples() : 0;
    const auto rate = lane.buffer != nullptr ? lane.buffer->sampleRate() : 0.0;
    mapping_.setContent(total, rate);
    mapping_.resetZoom();

    if (selectionEnd_ > total) {
        selectionStart_ = 0;
        selectionEnd_ = total;
    }

    layoutLanes();
    repaint();
}

void WaveformView::setStems(std::vector<LaneData> stems) {
    const auto previousCount = lanes_.size();

    // Lane 0 is the clip and is kept as-is. Stems follow in model order.
    lanes_.resize(1 + stems.size());
    for (std::size_t i = 0; i < stems.size(); ++i) {
        auto& lane = lanes_[i + 1];
        lane.isStem = true;
        lane.name = stems[i].name;
        lane.colour = stem_editor::theme::stemColours[i % 4];
        if (lane.buffer != stems[i].buffer || lane.peaks != stems[i].peaks) {
            lane.buffer = std::move(stems[i].buffer);
            bindPeaks(lane, stems[i].peaks);
        }
    }

    if (previousCount != lanes_.size()) {
        layoutLanes();
    }
    repaint();
}

void WaveformView::clear() {
    lanes_.clear();
    laneRects_.clear();
    mapping_.setContent(0, 0.0);
    selectionStart_ = 0;
    selectionEnd_ = 0;
    playhead_ = -1;
    repaint();
}

void WaveformView::bindPeaks(Lane& lane, const std::shared_ptr<const PeakCache>& peaks) {
    // The worker thread owns each envelope. Bind it only when it describes this buffer, because a
    // stale cache would draw the wrong clip.
    const bool matches = peaks != nullptr && lane.buffer != nullptr &&
                         peaks->totalSamples() == lane.buffer->numSamples() &&
                         peaks->numChannels() == lane.buffer->numChannels();
    lane.peaks = matches ? peaks : nullptr;
}

void WaveformView::setSelection(std::int64_t start, std::int64_t end) {
    const auto total = mapping_.totalSamples();
    auto a = std::clamp<std::int64_t>(start, 0, total);
    auto b = std::clamp<std::int64_t>(end, 0, total);
    if (a > b) {
        std::swap(a, b);
    }

    if (a == selectionStart_ && b == selectionEnd_) {
        return;
    }

    selectionStart_ = a;
    selectionEnd_ = b;
    repaint();
}

void WaveformView::setPlayheadSamples(std::int64_t sample) {
    if (sample == playhead_) {
        return;
    }

    const auto oldX = playhead_ >= 0 ? static_cast<int>(xForSample(playhead_)) : -1;
    playhead_ = sample;
    const auto newX = static_cast<int>(xForSample(sample));

    // Repaint only inside the plot. A line that sits off screen must not dirty the legend.
    const auto area = waveArea();
    const auto stripe = [&area](int x) {
        return area.withX(x - 2).withWidth(5).getIntersection(area);
    };
    if (oldX >= 0) {
        repaint(stripe(oldX));
    }
    repaint(stripe(newX));
}

void WaveformView::setLoopEnabled(bool enabled) {
    if (loopEnabled_ == enabled) {
        return;
    }
    loopEnabled_ = enabled;
    repaint();
}

void WaveformView::setDropHighlight(bool highlighted) {
    if (dropHighlight_ == highlighted) {
        return;
    }
    dropHighlight_ = highlighted;
    repaint();
}

void WaveformView::setGutterWidth(int pixels) {
    gutter_ = std::max(0, pixels);
    layoutLanes();
    repaint();
}

void WaveformView::layoutLanes() {
    laneRects_.assign(lanes_.size(), {});
    if (lanes_.empty()) {
        mapping_.setViewWidth(1.0);
        return;
    }

    auto area = laneArea();
    const auto stems = static_cast<int>(lanes_.size()) - 1;

    if (stems <= 0) {
        laneRects_.front() = area;
    } else {
        const auto mixHeight = std::max(72, static_cast<int>(area.getHeight() * 1.35f /
                                                             (1.35f + static_cast<float>(stems))));
        laneRects_.front() = area.removeFromTop(std::min(mixHeight, area.getHeight()));
        const auto each = std::max(44, area.getHeight() / stems);
        for (int i = 0; i < stems; ++i) {
            laneRects_[static_cast<std::size_t>(i + 1)] =
                (i == stems - 1) ? area : area.removeFromTop(std::min(each, area.getHeight()));
        }
    }

    mapping_.setViewWidth(std::max(1, waveArea().getWidth()));
    mapping_.clamp();
}

juce::Rectangle<int> WaveformView::laneArea() const {
    return getLocalBounds().withTrimmedBottom(kOverviewHeight).withTrimmedTop(4);
}

juce::Rectangle<int> WaveformView::waveArea() const {
    auto area = laneArea();
    return area.withTrimmedLeft(gutter_).withTrimmedRight(6);
}

juce::Rectangle<int> WaveformView::overviewArea() const {
    return getLocalBounds().removeFromBottom(kOverviewHeight).reduced(6, 2);
}

juce::Rectangle<int> WaveformView::laneBounds(int lane) const {
    if (lane < 0 || lane >= static_cast<int>(laneRects_.size())) {
        return {};
    }
    return laneRects_[static_cast<std::size_t>(lane)];
}

juce::Rectangle<int> WaveformView::laneControlBounds(int lane) const {
    auto bounds = laneBounds(lane);
    if (bounds.isEmpty()) {
        return {};
    }
    return bounds.withWidth(gutter_).reduced(6, 3);
}

std::int64_t WaveformView::sampleAtX(int x) const {
    const auto sample = mapping_.sampleForX(static_cast<double>(x) - waveArea().getX());
    return std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(sample)), 0,
                                    mapping_.totalSamples());
}

double WaveformView::xForSample(std::int64_t sample) const {
    return waveArea().getX() + mapping_.xForSample(static_cast<double>(sample));
}

bool WaveformView::selectionVisible() const {
    return selectionEnd_ > selectionStart_;
}

void WaveformView::notifySelection() {
    if (onSelectionChanged) {
        onSelectionChanged(selectionStart_, selectionEnd_);
    }
}

void WaveformView::paint(juce::Graphics& graphics) {
    graphics.fillAll(stem_editor::theme::background);

    if (lanes_.empty()) {
        graphics.setColour(stem_editor::theme::dimText);
        graphics.setFont(juce::FontOptions(15.0f));
        graphics.drawFittedText("Drop an audio file here, or click Load",
                                getLocalBounds().reduced(40), juce::Justification::centred, 2);
        drawOverview(graphics);
        return;
    }

    for (int i = 0; i < static_cast<int>(lanes_.size()); ++i) {
        drawLane(graphics, i, laneBounds(i));
    }

    // The plot owns every time-based element. The legend and the strip controls keep their paint.
    {
        juce::Graphics::ScopedSaveState clipped(graphics);
        graphics.reduceClipRegion(waveArea());
        drawSelection(graphics);
        drawPlayhead(graphics);
    }

    drawOverview(graphics);

    if (dropHighlight_) {
        auto area = laneArea().toFloat().reduced(3.0f);
        graphics.setColour(stem_editor::theme::accent.withAlpha(0.12f));
        graphics.fillRoundedRectangle(area, 6.0f);

        const float dashes[] = {6.0f, 4.0f};
        juce::Path dashed;
        dashed.addRoundedRectangle(area, 6.0f);
        juce::Path stroked;
        juce::PathStrokeType(1.5f).createDashedStroke(stroked, dashed, dashes, 2);
        graphics.setColour(stem_editor::theme::accent);
        graphics.strokePath(stroked, juce::PathStrokeType(1.5f));

        graphics.setColour(stem_editor::theme::text);
        graphics.setFont(juce::FontOptions(16.0f));
        graphics.drawText("Drop the audio file to load it", area.toNearestInt(),
                          juce::Justification::centred, false);
    }
}

void WaveformView::drawLane(juce::Graphics& graphics, int index, juce::Rectangle<int> bounds) const {
    if (bounds.isEmpty()) {
        return;
    }

    const auto& lane = lanes_[static_cast<std::size_t>(index)];

    graphics.setColour(index % 2 == 0 ? stem_editor::theme::panel : stem_editor::theme::panelAlt);
    graphics.fillRect(bounds);
    graphics.setColour(stem_editor::theme::gutter);
    graphics.fillRect(bounds.withWidth(gutter_));

    // Gutter: name plus a role tag.
    graphics.setColour(stem_editor::theme::text);
    graphics.setFont(juce::FontOptions(13.0f).withStyle("Bold"));
    graphics.drawText(lane.name, bounds.getX() + 10, bounds.getY() + 3,
                      std::max(10, gutter_ - 20), 16, juce::Justification::centredLeft, true);

    graphics.setColour(lane.isStem ? lane.colour : stem_editor::theme::dimText);
    graphics.setFont(juce::FontOptions(10.5f));
    graphics.drawText(lane.isStem ? "stem" : "original", bounds.getX() + 10, bounds.getY() + 19,
                      std::max(10, gutter_ - 20), 12, juce::Justification::centredLeft, true);

    auto wave = waveArea().withY(bounds.getY()).withHeight(bounds.getHeight());

    graphics.setColour(stem_editor::theme::outline);
    graphics.drawHorizontalLine(wave.getCentreY(), static_cast<float>(wave.getX()),
                                static_cast<float>(wave.getRight()));

    if (lane.buffer == nullptr) {
        graphics.setColour(stem_editor::theme::dimText.withAlpha(0.45f));
        graphics.setFont(juce::FontOptions(11.0f));
        graphics.drawText(lane.isStem ? "not separated yet" : "no audio",
                          wave.withTrimmedRight(12), juce::Justification::centredRight, false);
        return;
    }

    if (lane.peaks == nullptr || lane.peaks->isEmpty()) {
        graphics.setColour(stem_editor::theme::dimText.withAlpha(0.45f));
        graphics.setFont(juce::FontOptions(11.0f));
        graphics.drawText("waveform not ready", wave.withTrimmedRight(12),
                          juce::Justification::centredRight, false);
        return;
    }

    const auto channels = std::min(2, lane.buffer->numChannels());

    // Keep the two channels close together. A single tall lane would otherwise spread them far apart.
    const auto subHeight = std::clamp(wave.getHeight() / channels, 6, kMaxChannelHeight);
    const auto blockTop = wave.getY() + (wave.getHeight() - subHeight * channels) / 2;

    const auto spp = mapping_.samplesPerPixel();
    const auto level = lane.peaks->levelForSamplesPerPixel(spp);

    graphics.saveState();
    graphics.reduceClipRegion(wave);

    for (int c = 0; c < channels; ++c) {
        const juce::Rectangle<int> sub(wave.getX(), blockTop + c * subHeight, wave.getWidth(),
                                       subHeight);

        if (spp < 64.0 && lane.buffer->numSamples() < 20000000) {
            // Deep zoom: draw the samples themselves so the trace is smooth, not a staircase.
            const auto first = std::max<std::int64_t>(
                0, static_cast<std::int64_t>(std::floor(mapping_.sampleForX(0))));
            const auto last = std::min<std::int64_t>(
                lane.buffer->numSamples() - 1,
                static_cast<std::int64_t>(std::ceil(mapping_.sampleForX(sub.getWidth()))) + 1);

            if (last > first && (last - first) < 200000) {
                juce::Path path;
                const auto mid = static_cast<float>(sub.getCentreY());
                const auto half = static_cast<float>(sub.getHeight()) * 0.45f;
                const auto* data = lane.buffer->channelData(c);

                for (auto s = first; s <= last; ++s) {
                    const auto x = static_cast<float>(mapping_.xForSample(static_cast<double>(s))) +
                                   static_cast<float>(wave.getX());
                    const auto y = mid - data[s] * half;
                    if (s == first) {
                        path.startNewSubPath(x, y);
                    } else {
                        path.lineTo(x, y);
                    }
                }

                graphics.setColour(lane.colour.withAlpha(0.9f));
                graphics.strokePath(path, juce::PathStrokeType(1.0f));
                continue;
            }
        }

        // Peak envelope from the mip level that keeps about one or two buckets per pixel.
        graphics.setColour(lane.colour.withAlpha(0.85f));
        const auto mid = static_cast<float>(sub.getCentreY());
        const auto half = static_cast<float>(sub.getHeight()) * 0.45f;

        for (int x = 0; x < sub.getWidth(); ++x) {
            const auto s0 = static_cast<std::int64_t>(std::floor(mapping_.sampleForX(x)));
            const auto s1 = static_cast<std::int64_t>(std::ceil(mapping_.sampleForX(x + 1)));
            const auto peak = lane.peaks->range(c, s0, s1, level);

            const auto top = mid - peak.max * half;
            const auto bottom = mid - peak.min * half;
            graphics.fillRect(sub.getX() + x, static_cast<int>(top), 1,
                              std::max(1, static_cast<int>(bottom - top)));
        }
    }

    graphics.restoreState();
}

void WaveformView::drawSelection(juce::Graphics& graphics) const {
    const auto total = mapping_.totalSamples();
    if (total <= 0) {
        return;
    }

    auto wave = waveArea();

    // Context pad zone: what the model will actually see around the selection.
    if (selectionVisible() && contextPadSeconds_ > 0.0 && mapping_.sampleRate() > 0.0) {
        const auto pad = static_cast<std::int64_t>(contextPadSeconds_ * mapping_.sampleRate());
        const auto before = std::max<std::int64_t>(0, selectionStart_ - pad);
        const auto after = std::min<std::int64_t>(total, selectionEnd_ + pad);

        graphics.setColour(stem_editor::theme::padZone.withAlpha(0.10f));
        if (selectionStart_ > before) {
            const auto x0 = static_cast<float>(xForSample(before));
            const auto x1 = static_cast<float>(xForSample(selectionStart_));
            graphics.fillRect(x0, static_cast<float>(wave.getY()), x1 - x0,
                              static_cast<float>(wave.getHeight()));
        }
        if (after > selectionEnd_) {
            const auto x0 = static_cast<float>(xForSample(selectionEnd_));
            const auto x1 = static_cast<float>(xForSample(after));
            graphics.fillRect(x0, static_cast<float>(wave.getY()), x1 - x0,
                              static_cast<float>(wave.getHeight()));
        }
    }

    if (!selectionVisible()) {
        return;
    }

    const auto x0 = static_cast<float>(xForSample(selectionStart_));
    const auto x1 = static_cast<float>(xForSample(selectionEnd_));
    if (x1 - x0 < kMinSelectionPixels) {
        return;
    }

    graphics.setColour(stem_editor::theme::selection.withAlpha(0.16f));
    graphics.fillRect(x0, static_cast<float>(wave.getY()), x1 - x0,
                      static_cast<float>(wave.getHeight()));

    graphics.setColour(stem_editor::theme::selection.withAlpha(0.9f));
    graphics.fillRect(juce::Rectangle<float>(x0 - 0.5f, static_cast<float>(wave.getY()), 1.0f,
                                             static_cast<float>(wave.getHeight())));
    graphics.fillRect(juce::Rectangle<float>(x1 - 0.5f, static_cast<float>(wave.getY()), 1.0f,
                                             static_cast<float>(wave.getHeight())));

    // Edge handles: small caps at the top and bottom so they read as draggable.
    graphics.setColour(stem_editor::theme::selection);
    graphics.fillRect(x0 - 2.0f, static_cast<float>(wave.getY()), 4.0f, 8.0f);
    graphics.fillRect(x0 - 2.0f, static_cast<float>(wave.getBottom() - 8), 4.0f, 8.0f);
    graphics.fillRect(x1 - 2.0f, static_cast<float>(wave.getY()), 4.0f, 8.0f);
    graphics.fillRect(x1 - 2.0f, static_cast<float>(wave.getBottom() - 8), 4.0f, 8.0f);

    if (x1 - x0 > 76.0f) {
        const auto label = secondsLabel(selectionEnd_ - selectionStart_, mapping_.sampleRate());
        juce::Rectangle<float> chip(x0 + 4.0f, static_cast<float>(wave.getY() + 4), 64.0f, 15.0f);
        graphics.setColour(stem_editor::theme::background.withAlpha(0.75f));
        graphics.fillRoundedRectangle(chip, 3.0f);
        graphics.setColour(stem_editor::theme::text);
        graphics.setFont(juce::FontOptions(10.5f));
        graphics.drawText(label, chip, juce::Justification::centred, false);
    }

    if (loopEnabled_) {
        graphics.setColour(stem_editor::theme::ok.withAlpha(0.5f));
        graphics.drawRect(x0, static_cast<float>(wave.getY()), x1 - x0,
                          static_cast<float>(wave.getHeight()), 1.0f);
    }
}

void WaveformView::drawPlayhead(juce::Graphics& graphics) const {
    if (playhead_ < 0 || !mapping_.isSampleVisible(static_cast<double>(playhead_))) {
        return;
    }

    const auto area = waveArea();
    const auto x = static_cast<float>(xForSample(playhead_));
    if (x < static_cast<float>(area.getX()) || x > static_cast<float>(area.getRight())) {
        return;
    }

    graphics.setColour(stem_editor::theme::playhead.withAlpha(0.85f));
    graphics.fillRect(juce::Rectangle<float>(x - 0.5f, static_cast<float>(area.getY()), 1.5f,
                                             static_cast<float>(area.getHeight())));
}

void WaveformView::drawOverview(juce::Graphics& graphics) const {
    auto area = overviewArea();
    if (area.isEmpty()) {
        return;
    }

    graphics.setColour(stem_editor::theme::panelAlt);
    graphics.fillRoundedRectangle(area.toFloat(), 3.0f);

    if (!lanes_.empty()) {
        const auto& lane = lanes_.front();
        if (lane.peaks != nullptr && !lane.peaks->isEmpty()) {
            const auto level = std::max(0, lane.peaks->levelCount() - 1);
            const auto mid = static_cast<float>(area.getCentreY());
            const auto half = static_cast<float>(area.getHeight()) * 0.42f;
            const auto total = static_cast<double>(mapping_.totalSamples());

            graphics.setColour(stem_editor::theme::dimText.withAlpha(0.65f));
            for (int x = 0; x < area.getWidth(); ++x) {
                const auto s0 = static_cast<std::int64_t>(total * x / area.getWidth());
                const auto s1 = static_cast<std::int64_t>(total * (x + 1) / area.getWidth());
                const auto peak = lane.peaks->range(0, s0, s1, level);
                const auto top = mid - peak.max * half;
                const auto bottom = mid - peak.min * half;
                graphics.fillRect(area.getX() + x, static_cast<int>(top), 1,
                                  std::max(1, static_cast<int>(bottom - top)));
            }
        }
    }

    if (mapping_.totalSamples() > 0) {
        // The thumb stays inside the bar at every zoom level. Its width never drops below the grab
        // minimum, so the right end never leaves the visible track.
        const auto thumb = mapping_.scrollThumb(static_cast<double>(area.getX()),
                                                static_cast<double>(area.getWidth()),
                                                kMinThumbWidth);
        const juce::Rectangle<float> viewport(static_cast<float>(thumb.left),
                                              static_cast<float>(area.getY()),
                                              static_cast<float>(thumb.width),
                                              static_cast<float>(area.getHeight()));
        graphics.setColour(stem_editor::theme::accent.withAlpha(0.18f));
        graphics.fillRect(viewport);
        graphics.setColour(stem_editor::theme::accent.withAlpha(0.8f));
        graphics.drawRect(viewport, 1.0f);
    }
}

void WaveformView::resized() {
    layoutLanes();
    repaint();
}

void WaveformView::dragOverviewTo(int x) {
    const auto bar = overviewArea();
    if (bar.isEmpty() || mapping_.totalSamples() <= 0) {
        return;
    }

    // Map the pointer across the thumb travel, not across the whole bar. The mapping keeps the
    // view start inside the clip, so an over-drag stops at either end.
    const auto barLeft = static_cast<double>(bar.getX());
    const auto barWidth = static_cast<double>(bar.getWidth());
    const auto thumb = mapping_.scrollThumb(barLeft, barWidth, kMinThumbWidth);
    const auto travel = std::max(0.0, barWidth - thumb.width);
    const auto thumbLeft =
        std::clamp(static_cast<double>(x) - overviewGrabOffset_, barLeft, barLeft + travel);

    mapping_.setViewStartSamples(
        mapping_.viewStartForThumbLeft(thumbLeft, barLeft, barWidth, kMinThumbWidth));
    repaint();
    if (onViewChanged) {
        onViewChanged();
    }
}

void WaveformView::mouseDown(const juce::MouseEvent& event) {
    if (auto* parent = getParentComponent()) {
        parent->grabKeyboardFocus();
    }

    const auto position = event.getPosition();

    if (overviewArea().contains(position)) {
        drag_ = DragMode::Overview;

        const auto bar = overviewArea();
        const auto thumb = mapping_.scrollThumb(static_cast<double>(bar.getX()),
                                                static_cast<double>(bar.getWidth()),
                                                kMinThumbWidth);
        const auto x = static_cast<double>(position.getX());
        const bool onThumb = x >= thumb.left && x <= thumb.left + thumb.width;

        // A grab inside the thumb keeps its offset. A click elsewhere centres the thumb on the
        // pointer, so the view jumps to that point.
        overviewGrabOffset_ = onThumb ? x - thumb.left : thumb.width * 0.5;
        dragOverviewTo(position.getX());
        return;
    }

    if (!waveArea().contains(position) || mapping_.totalSamples() <= 0) {
        return;
    }

    if (event.mods.isMiddleButtonDown() || event.mods.isShiftDown()) {
        drag_ = DragMode::Pan;
        dragStartX_ = position.getX();
        return;
    }

    const auto hit = hitTestSelection(xForSample(selectionStart_), xForSample(selectionEnd_),
                                      static_cast<double>(position.getX()),
                                      static_cast<double>(kHandleTolerance));

    if (hit == SelectionHit::StartHandle && selectionVisible()) {
        drag_ = DragMode::MoveStart;
        dragStartSelection_ = selectionEnd_;
        return;
    }
    if (hit == SelectionHit::EndHandle && selectionVisible()) {
        drag_ = DragMode::MoveEnd;
        dragStartSelection_ = selectionStart_;
        return;
    }

    drag_ = DragMode::NewSelection;
    anchorSample_ = sampleAtX(position.getX());
    setSelection(anchorSample_, anchorSample_);
    notifySelection();

    if (onSeek) {
        onSeek(anchorSample_);
    }
}

void WaveformView::mouseDrag(const juce::MouseEvent& event) {
    const auto position = event.getPosition();

    switch (drag_) {
    case DragMode::Pan:
        mapping_.panByPixels(static_cast<double>(dragStartX_ - position.getX()));
        dragStartX_ = position.getX();
        repaint();
        if (onViewChanged) {
            onViewChanged();
        }
        break;

    case DragMode::NewSelection: {
        const auto sample = sampleAtX(position.getX());
        setSelection(std::min(anchorSample_, sample), std::max(anchorSample_, sample));
        notifySelection();
        break;
    }

    case DragMode::MoveStart:
        setSelection(std::min(sampleAtX(position.getX()), dragStartSelection_), dragStartSelection_);
        notifySelection();
        break;

    case DragMode::MoveEnd:
        setSelection(dragStartSelection_, std::max(sampleAtX(position.getX()), dragStartSelection_));
        notifySelection();
        break;

    case DragMode::Overview:
        dragOverviewTo(position.getX());
        break;

    case DragMode::None:
    default:
        break;
    }
}

void WaveformView::mouseUp(const juce::MouseEvent&) {
    if (drag_ == DragMode::NewSelection && selectionEnd_ - selectionStart_ < 2) {
        setSelection(anchorSample_, anchorSample_);
        notifySelection();
    }
    drag_ = DragMode::None;
}

void WaveformView::mouseMove(const juce::MouseEvent& event) {
    updateCursor(event.getPosition());
}

void WaveformView::updateCursor(juce::Point<int> position) {
    if (overviewArea().contains(position)) {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        return;
    }

    if (!waveArea().contains(position)) {
        setMouseCursor(juce::MouseCursor::NormalCursor);
        return;
    }

    const auto hit = hitTestSelection(xForSample(selectionStart_), xForSample(selectionEnd_),
                                      static_cast<double>(position.getX()),
                                      static_cast<double>(kHandleTolerance));

    setMouseCursor(hit == SelectionHit::StartHandle || hit == SelectionHit::EndHandle
                       ? juce::MouseCursor::LeftRightResizeCursor
                       : juce::MouseCursor::IBeamCursor);
}

void WaveformView::mouseDoubleClick(const juce::MouseEvent& event) {
    if (!waveArea().contains(event.getPosition())) {
        return;
    }

    mapping_.resetZoom();
    repaint();
    if (onViewChanged) {
        onViewChanged();
    }
}

void WaveformView::mouseWheelMove(const juce::MouseEvent& event,
                                  const juce::MouseWheelDetails& wheel) {
    if (mapping_.totalSamples() <= 0) {
        return;
    }

    const auto anchor = static_cast<double>(event.getPosition().getX() - waveArea().getX());
    const auto delta = static_cast<double>(wheel.deltaY);

    if (event.mods.isShiftDown() || event.mods.isAltDown()) {
        mapping_.panByPixels(-delta * 240.0);
    } else if (std::abs(delta) > 1e-4) {
        mapping_.zoomAt(anchor, delta > 0.0 ? 1.0 / 1.3 : 1.3);
    }

    repaint();
    if (onViewChanged) {
        onViewChanged();
    }
}
