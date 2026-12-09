#include "WaveformView.h"

#include "GetStemmedTheme.h"

#include <algorithm>
#include <cmath>

using namespace get_stemmed;

namespace {

constexpr int kOverviewHeight = 18;
constexpr int kRulerHeight = 16;
constexpr int kMaxChannelHeight = 150;
constexpr int kHandleTolerance = 6;
constexpr float kHandleWidth = 7.0f;
constexpr float kHandleHeight = 12.0f;
constexpr double kMinSelectionPixels = 1.0;
constexpr double kMinThumbWidth = 10.0;
constexpr double kMinTickSpacingPixels = 80.0;

juce::String secondsLabel(std::int64_t samples, double rate) {
    if (!(rate > 0.0)) {
        return {};
    }
    return juce::String(static_cast<double>(samples) / rate, 3) + " s";
}

// Minutes, seconds and optional milliseconds. A fixed width keeps the ruler labels steady.
juce::String clockLabel(double seconds, bool withMillis) {
    const auto totalMs = static_cast<long long>(std::llround(seconds * 1000.0));
    const auto minutes = totalMs / 60000;
    const auto secs = (totalMs % 60000) / 1000;
    const auto millis = totalMs % 1000;

    auto text = juce::String(minutes) + ":" + juce::String(secs).paddedLeft('0', 2);
    if (withMillis) {
        text << "." << juce::String(millis).paddedLeft('0', 3);
    }
    return text;
}

// The smallest round step that keeps two labels about 80 px apart.
double chooseTickStep(double samplesPerPixel, double sampleRate) {
    static constexpr double steps[] = {0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2,
                                       0.5,   1.0,   2.0,   5.0,  10.0, 15.0, 30.0, 60.0,
                                       120.0, 300.0, 600.0};
    constexpr auto count = sizeof(steps) / sizeof(steps[0]);

    if (!(samplesPerPixel > 0.0) || !(sampleRate > 0.0)) {
        return steps[count - 1];
    }

    const auto pixelsPerSecond = sampleRate / samplesPerPixel;
    for (const auto step : steps) {
        if (step * pixelsPerSecond >= kMinTickSpacingPixels) {
            return step;
        }
    }
    return steps[count - 1];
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
    lane.colour = get_stemmed::theme::mixWave;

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
        lane.colour = get_stemmed::theme::stemColours[i % 4];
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
    const auto ruler = rulerArea();
    const auto stripe = [&area, &ruler, this](int x) {
        repaint(area.withX(x - 2).withWidth(5).getIntersection(area));
        repaint(ruler.withX(x - 5).withWidth(11).getIntersection(ruler));
    };
    if (oldX >= 0) {
        stripe(oldX);
    }
    stripe(newX);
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
    return getLocalBounds().withTrimmedBottom(kOverviewHeight).withTrimmedTop(kRulerHeight);
}

// The ruler sits above the lanes and shares their X range, so a tick lines up with the samples.
juce::Rectangle<int> WaveformView::rulerArea() const {
    return getLocalBounds().withTrimmedBottom(kOverviewHeight).removeFromTop(kRulerHeight)
        .withTrimmedLeft(gutter_).withTrimmedRight(6);
}

juce::Rectangle<int> WaveformView::waveArea() const {
    auto area = laneArea();
    return area.withTrimmedLeft(gutter_).withTrimmedRight(6);
}

// The overview bar spans the same X range as the plot, so both describe one timeline.
juce::Rectangle<int> WaveformView::overviewArea() const {
    return getLocalBounds().removeFromBottom(kOverviewHeight).reduced(0, 2)
        .withTrimmedLeft(gutter_).withTrimmedRight(6);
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
    return bounds.withWidth(gutter_).reduced(10, 3);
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
    graphics.fillAll(get_stemmed::theme::background);
    drawRuler(graphics);

    if (lanes_.empty()) {
        auto box = getLocalBounds().withTrimmedTop(kRulerHeight).reduced(40);
        const auto titleArea = box.withSizeKeepingCentre(box.getWidth(), 22).translated(0, -12);

        graphics.setColour(get_stemmed::theme::text);
        graphics.setFont(juce::FontOptions(15.0f));
        graphics.drawFittedText("Drop an audio file here, or click Load", titleArea,
                                juce::Justification::centred, 1);

        graphics.setColour(get_stemmed::theme::dimText.withAlpha(0.7f));
        graphics.setFont(juce::FontOptions(12.0f));
        graphics.drawText("WAV, FLAC, AIFF, MP3", titleArea.translated(0, 26),
                          juce::Justification::centred, false);
        return;
    }

    for (int i = 0; i < static_cast<int>(lanes_.size()); ++i) {
        drawLane(graphics, i, laneBounds(i));
    }

    // The plot owns every time-based element. The legend and the strip controls keep their paint.
    {
        juce::Graphics::ScopedSaveState clipped(graphics);
        graphics.reduceClipRegion(waveArea());
        drawGrid(graphics);
        drawSelection(graphics);
        drawPlayhead(graphics);
    }

    drawOverview(graphics);

    if (dropHighlight_) {
        auto area = laneArea().toFloat().reduced(3.0f);
        graphics.setColour(get_stemmed::theme::accent.withAlpha(0.12f));
        graphics.fillRoundedRectangle(area, 6.0f);

        const float dashes[] = {6.0f, 4.0f};
        juce::Path dashed;
        dashed.addRoundedRectangle(area, 6.0f);
        juce::Path stroked;
        juce::PathStrokeType(1.5f).createDashedStroke(stroked, dashed, dashes, 2);
        graphics.setColour(get_stemmed::theme::accent);
        graphics.strokePath(stroked, juce::PathStrokeType(1.5f));

        graphics.setColour(get_stemmed::theme::text);
        graphics.setFont(juce::FontOptions(16.0f));
        graphics.drawText("Drop the audio file to load it", area.toNearestInt(),
                          juce::Justification::centred, false);
    }
}

void WaveformView::drawRuler(juce::Graphics& graphics) const {
    const auto bar =
        getLocalBounds().withTrimmedBottom(kOverviewHeight).removeFromTop(kRulerHeight);
    if (bar.isEmpty()) {
        return;
    }

    graphics.setColour(get_stemmed::theme::panel);
    graphics.fillRect(bar);
    graphics.setColour(get_stemmed::theme::gutter);
    graphics.fillRect(bar.withWidth(gutter_));
    graphics.setColour(get_stemmed::theme::outline);
    graphics.drawHorizontalLine(bar.getBottom() - 1, 0.0f, static_cast<float>(getWidth()));
    graphics.fillRect(gutter_ - 1, bar.getY(), 1, bar.getHeight());

    if (mapping_.totalSamples() <= 0 || !(mapping_.sampleRate() > 0.0)) {
        return;
    }

    const auto area = rulerArea();
    const auto rate = mapping_.sampleRate();
    const auto step = chooseTickStep(mapping_.samplesPerPixel(), rate);
    const auto showMillis = step < 1.0;
    const auto start = mapping_.viewStartSamples() / rate;
    const auto end = mapping_.viewEndSamples() / rate;

    graphics.setFont(juce::FontOptions(10.0f));

    for (auto t = std::ceil(start / step) * step; t <= end + 1e-9; t += step) {
        const auto x = static_cast<float>(xForSample(static_cast<std::int64_t>(t * rate)));
        if (x < static_cast<float>(area.getX()) || x > static_cast<float>(area.getRight())) {
            continue;
        }

        graphics.setColour(get_stemmed::theme::dimText.withAlpha(0.6f));
        graphics.fillRect(x, static_cast<float>(area.getBottom() - 4), 1.0f, 3.0f);

        // A label that would spill past the right edge stays off, so nothing is cut in half.
        if (x + 64.0f > static_cast<float>(area.getRight())) {
            continue;
        }

        graphics.setColour(get_stemmed::theme::dimText);
        graphics.drawText(clockLabel(t, showMillis),
                          juce::Rectangle<int>(static_cast<int>(x) + 3, area.getY(), 80,
                                               kRulerHeight - 3),
                          juce::Justification::centredLeft, false);
    }

    // The playhead gets a head in the ruler, so it is never mistaken for the selection edge.
    if (playhead_ >= 0 && mapping_.isSampleVisible(static_cast<double>(playhead_))) {
        const auto x = static_cast<float>(xForSample(playhead_));
        if (x >= static_cast<float>(area.getX()) && x <= static_cast<float>(area.getRight())) {
            juce::Path head;
            const auto bottom = static_cast<float>(area.getBottom() - 1);
            head.addTriangle(x - 4.0f, bottom - 6.0f, x + 4.0f, bottom - 6.0f, x, bottom);
            graphics.setColour(get_stemmed::theme::playhead);
            graphics.fillPath(head);
        }
    }
}

void WaveformView::drawGrid(juce::Graphics& graphics) const {
    if (mapping_.totalSamples() <= 0 || !(mapping_.sampleRate() > 0.0)) {
        return;
    }

    const auto wave = waveArea();
    const auto rate = mapping_.sampleRate();
    const auto step = chooseTickStep(mapping_.samplesPerPixel(), rate);
    const auto start = mapping_.viewStartSamples() / rate;
    const auto end = mapping_.viewEndSamples() / rate;

    graphics.setColour(get_stemmed::theme::gridLine);

    for (auto t = std::ceil(start / step) * step; t <= end + 1e-9; t += step) {
        const auto x = static_cast<float>(xForSample(static_cast<std::int64_t>(t * rate)));
        if (x < static_cast<float>(wave.getX()) || x > static_cast<float>(wave.getRight())) {
            continue;
        }
        graphics.fillRect(x, static_cast<float>(wave.getY()), 1.0f,
                          static_cast<float>(wave.getHeight()));
    }
}

void WaveformView::drawLane(juce::Graphics& graphics, int index, juce::Rectangle<int> bounds) const {
    if (bounds.isEmpty()) {
        return;
    }

    const auto& lane = lanes_[static_cast<std::size_t>(index)];

    graphics.setColour(index % 2 == 0 ? get_stemmed::theme::panel : get_stemmed::theme::panelAlt);
    graphics.fillRect(bounds);
    graphics.setColour(get_stemmed::theme::gutter);
    graphics.fillRect(bounds.withWidth(gutter_));

    // A track colour bar, the same way a DAW marks a track. The strip controls sit under the name.
    graphics.setColour(index == 0 ? get_stemmed::theme::dimText : lane.colour);
    graphics.fillRect(bounds.getX(), bounds.getY(), 3, bounds.getHeight());

    graphics.setColour(get_stemmed::theme::text);
    graphics.setFont(juce::FontOptions(12.0f).withStyle("Bold"));
    graphics.drawText(lane.name, bounds.getX() + 10, bounds.getY() + 4,
                      std::max(10, gutter_ - 18), 16, juce::Justification::centredLeft, true);

    // The clip lane has no strip, so the space under the name carries the clip facts.
    if (index == 0 && lane.buffer != nullptr && lane.buffer->sampleRate() > 0.0) {
        const auto seconds = static_cast<double>(lane.buffer->numSamples()) / lane.buffer->sampleRate();
        const auto info = juce::String(lane.buffer->sampleRate() / 1000.0, 1) + " kHz   " +
                          juce::String(lane.buffer->numChannels()) + " ch   " +
                          clockLabel(seconds, false);

        graphics.setColour(get_stemmed::theme::dimText.withAlpha(0.85f));
        graphics.setFont(juce::FontOptions(10.0f));
        graphics.drawText(info, bounds.getX() + 10, bounds.getY() + 20, std::max(10, gutter_ - 18),
                          12, juce::Justification::centredLeft, true);
    }

    // A divider under each lane, so two lanes never read as one band.
    graphics.setColour(get_stemmed::theme::outline);
    graphics.drawHorizontalLine(bounds.getBottom() - 1, static_cast<float>(bounds.getX()),
                                static_cast<float>(bounds.getRight()));
    graphics.fillRect(gutter_ - 1, bounds.getY(), 1, bounds.getHeight());

    auto wave = waveArea().withY(bounds.getY()).withHeight(bounds.getHeight());

    if (lane.buffer == nullptr) {
        graphics.setColour(get_stemmed::theme::outline);
        graphics.drawHorizontalLine(wave.getCentreY(), static_cast<float>(wave.getX()),
                                    static_cast<float>(wave.getRight()));
        graphics.setColour(get_stemmed::theme::dimText.withAlpha(0.45f));
        graphics.setFont(juce::FontOptions(11.0f));
        graphics.drawText(lane.isStem ? "not separated yet" : "no audio",
                          wave.withTrimmedRight(12), juce::Justification::centredRight, false);
        return;
    }

    if (lane.peaks == nullptr || lane.peaks->isEmpty()) {
        graphics.setColour(get_stemmed::theme::outline);
        graphics.drawHorizontalLine(wave.getCentreY(), static_cast<float>(wave.getX()),
                                    static_cast<float>(wave.getRight()));
        graphics.setColour(get_stemmed::theme::dimText.withAlpha(0.45f));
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

    // One zero line per channel. It also stands in for silence once the envelope skips a quiet bucket.
    graphics.setColour(get_stemmed::theme::outline);
    for (int c = 0; c < channels; ++c) {
        graphics.drawHorizontalLine(blockTop + c * subHeight + subHeight / 2,
                                    static_cast<float>(wave.getX()),
                                    static_cast<float>(wave.getRight()));
    }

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

            // A quiet bucket shows only the zero line. A bright stripe across silence reads as signal.
            if (peak.max - peak.min < 0.004f) {
                continue;
            }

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

        // A light hatch marks the pad as context. A flat amber wash read as a third selection.
        const auto drawPad = [&graphics, &wave](float left, float right, float edge) {
            const juce::Rectangle<float> zone(left, static_cast<float>(wave.getY()),
                                              right - left, static_cast<float>(wave.getHeight()));
            if (zone.getWidth() <= 0.0f) {
                return;
            }

            graphics.setColour(get_stemmed::theme::padZone.withAlpha(0.04f));
            graphics.fillRect(zone);

            {
                juce::Graphics::ScopedSaveState saved(graphics);
                graphics.reduceClipRegion(zone.toNearestInt());
                graphics.setColour(get_stemmed::theme::padZone.withAlpha(0.12f));
                for (auto x = zone.getX() - zone.getHeight(); x < zone.getRight(); x += 8.0f) {
                    graphics.drawLine(x, zone.getBottom(), x + zone.getHeight(), zone.getY(), 1.0f);
                }
            }

            if (edge >= 0.0f) {
                const juce::Line<float> boundary(edge + 0.5f, zone.getY(), edge + 0.5f,
                                                 zone.getBottom());
                const float dashes[] = {4.0f, 3.0f};
                juce::Path line;
                line.addLineSegment(boundary, 1.0f);
                juce::Path dashed;
                juce::PathStrokeType(1.0f).createDashedStroke(dashed, line, dashes, 2);
                graphics.setColour(get_stemmed::theme::padZone.withAlpha(0.7f));
                graphics.fillPath(dashed);
            }
        };

        if (selectionStart_ > before) {
            drawPad(static_cast<float>(xForSample(before)),
                    static_cast<float>(xForSample(selectionStart_)),
                    static_cast<float>(xForSample(before)));
        }
        if (after > selectionEnd_) {
            drawPad(static_cast<float>(xForSample(selectionEnd_)),
                    static_cast<float>(xForSample(after)),
                    static_cast<float>(xForSample(after)));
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

    graphics.setColour(get_stemmed::theme::selection.withAlpha(0.22f));
    graphics.fillRect(x0, static_cast<float>(wave.getY()), x1 - x0,
                      static_cast<float>(wave.getHeight()));

    graphics.setColour(get_stemmed::theme::selection.withAlpha(0.9f));
    graphics.fillRect(juce::Rectangle<float>(x0 - 0.5f, static_cast<float>(wave.getY()), 1.0f,
                                             static_cast<float>(wave.getHeight())));
    graphics.fillRect(juce::Rectangle<float>(x1 - 0.5f, static_cast<float>(wave.getY()), 1.0f,
                                             static_cast<float>(wave.getHeight())));

    // Edge handles: flags that point into the selection, so a 6 px grab target stays visible.
    const auto startColour = hoverEdge_ == 1 ? get_stemmed::theme::selection.brighter(0.45f)
                                             : get_stemmed::theme::selection;
    const auto endColour = hoverEdge_ == 2 ? get_stemmed::theme::selection.brighter(0.45f)
                                           : get_stemmed::theme::selection;
    const auto top = static_cast<float>(wave.getY());
    const auto bottom = static_cast<float>(wave.getBottom());

    graphics.setColour(startColour);
    graphics.fillRect(x0, top, kHandleWidth, kHandleHeight);
    graphics.fillRect(x0, bottom - kHandleHeight, kHandleWidth, kHandleHeight);

    graphics.setColour(endColour);
    graphics.fillRect(x1 - kHandleWidth, top, kHandleWidth, kHandleHeight);
    graphics.fillRect(x1 - kHandleWidth, bottom - kHandleHeight, kHandleWidth, kHandleHeight);

    if (x1 - x0 > 96.0f && mapping_.sampleRate() > 0.0) {
        const auto startLabel =
            clockLabel(static_cast<double>(selectionStart_) / mapping_.sampleRate(), true);
        const auto label = startLabel + "  " +
                           secondsLabel(selectionEnd_ - selectionStart_, mapping_.sampleRate());

        const auto font = juce::Font(juce::FontOptions(10.5f));
        const auto chipWidth =
            std::min(x1 - x0 - 14.0f, juce::GlyphArrangement::getStringWidth(font, label) + 12.0f);
        const juce::Rectangle<float> chip(x0 + kHandleWidth + 1.0f, top + 4.0f, chipWidth, 15.0f);

        graphics.setColour(get_stemmed::theme::background.withAlpha(0.78f));
        graphics.fillRoundedRectangle(chip, 3.0f);
        graphics.setColour(get_stemmed::theme::text);
        graphics.setFont(font);
        graphics.drawText(label, chip, juce::Justification::centred, true);
    }

    if (loopEnabled_) {
        graphics.setColour(get_stemmed::theme::ok.withAlpha(0.5f));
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

    graphics.setColour(get_stemmed::theme::playhead.withAlpha(0.9f));
    graphics.fillRect(juce::Rectangle<float>(x - 0.5f, static_cast<float>(area.getY()), 1.5f,
                                             static_cast<float>(area.getHeight())));
}

void WaveformView::drawOverview(juce::Graphics& graphics) const {
    auto area = overviewArea();
    if (area.isEmpty()) {
        return;
    }

    graphics.setColour(get_stemmed::theme::panelAlt);
    graphics.fillRoundedRectangle(area.toFloat(), 3.0f);

    if (!lanes_.empty()) {
        const auto& lane = lanes_.front();
        if (lane.peaks != nullptr && !lane.peaks->isEmpty()) {
            const auto level = std::max(0, lane.peaks->levelCount() - 1);
            const auto mid = static_cast<float>(area.getCentreY());
            const auto half = static_cast<float>(area.getHeight()) * 0.42f;
            const auto total = static_cast<double>(mapping_.totalSamples());

            graphics.setColour(get_stemmed::theme::dimText.withAlpha(0.65f));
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

        // When the whole clip is in view the thumb fills the bar. A plain outline says the clip is
        // fully visible and does not turn the strip into a second progress bar.
        const bool wholeClipVisible = thumb.width >= static_cast<double>(area.getWidth()) - 0.5;
        if (wholeClipVisible) {
            graphics.setColour(get_stemmed::theme::accent.withAlpha(0.55f));
            graphics.drawRect(viewport, 1.0f);
        } else {
            graphics.setColour(get_stemmed::theme::accent.withAlpha(0.18f));
            graphics.fillRect(viewport);
            graphics.setColour(get_stemmed::theme::accent.withAlpha(0.8f));
            graphics.drawRect(viewport, 1.0f);
        }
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

void WaveformView::mouseExit(const juce::MouseEvent&) {
    if (hoverEdge_ != 0) {
        hoverEdge_ = 0;
        repaint();
    }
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

    const auto edge = !selectionVisible() ? 0
                       : hit == SelectionHit::StartHandle ? 1
                       : hit == SelectionHit::EndHandle   ? 2
                                                          : 0;
    if (edge != hoverEdge_) {
        hoverEdge_ = edge;
        repaint();
    }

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
