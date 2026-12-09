#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <dsp_core/AudioBlock.h>
#include <dsp_core/TimelineMapping.h>
#include <dsp_core/WaveformPeaks.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// Edison-style stacked waveform view: the loaded clip on top, one lane per separated stem below.
// Draws from immutable peak caches that the worker thread builds, owns zoom/pan, the regional
// selection and the playhead. It never touches the audio thread or the disk, and it never scans
// samples on the message thread.
class WaveformView final : public juce::Component {
public:
    struct LaneData {
        juce::String name;
        std::shared_ptr<const get_stemmed::AudioBuffer> buffer;
        std::shared_ptr<const get_stemmed::PeakCache> peaks;
    };

    WaveformView();
    ~WaveformView() override = default;

    void setDocument(std::shared_ptr<const get_stemmed::AudioBuffer> mix,
                     std::shared_ptr<const get_stemmed::PeakCache> peaks, const juce::String& name);
    void setStems(std::vector<LaneData> stems);
    void clear();

    void setSelection(std::int64_t start, std::int64_t end);
    [[nodiscard]] std::int64_t selectionStart() const noexcept { return selectionStart_; }
    [[nodiscard]] std::int64_t selectionEnd() const noexcept { return selectionEnd_; }

    void setPlayheadSamples(std::int64_t sample);
    void setLoopEnabled(bool enabled);
    void setDropHighlight(bool highlighted);
    void setContextPadSeconds(double seconds) noexcept { contextPadSeconds_ = seconds; }
    void setGutterWidth(int pixels);
    void layoutLanes();

    [[nodiscard]] int laneCount() const noexcept { return static_cast<int>(lanes_.size()); }
    [[nodiscard]] juce::Rectangle<int> laneBounds(int lane) const;
    [[nodiscard]] juce::Rectangle<int> laneControlBounds(int lane) const;

    [[nodiscard]] get_stemmed::TimelineMapping& mapping() noexcept { return mapping_; }
    [[nodiscard]] const get_stemmed::TimelineMapping& mapping() const noexcept { return mapping_; }

    std::function<void(std::int64_t, std::int64_t)> onSelectionChanged;
    std::function<void(std::int64_t)> onSeek;
    std::function<void()> onViewChanged;

    void paint(juce::Graphics& graphics) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;

private:
    enum class DragMode { None, NewSelection, MoveStart, MoveEnd, Pan, Overview };

    struct Lane {
        juce::String name;
        std::shared_ptr<const get_stemmed::AudioBuffer> buffer;
        std::shared_ptr<const get_stemmed::PeakCache> peaks;
        bool isStem = false;
        juce::Colour colour;
    };

    void bindPeaks(Lane& lane, const std::shared_ptr<const get_stemmed::PeakCache>& peaks);
    void drawLane(juce::Graphics& graphics, int index, juce::Rectangle<int> bounds) const;
    void drawRuler(juce::Graphics& graphics) const;
    void drawGrid(juce::Graphics& graphics) const;
    void drawSelection(juce::Graphics& graphics) const;
    void drawPlayhead(juce::Graphics& graphics) const;
    void drawOverview(juce::Graphics& graphics) const;
    void dragOverviewTo(int x);

    [[nodiscard]] juce::Rectangle<int> laneArea() const;
    [[nodiscard]] juce::Rectangle<int> rulerArea() const;
    [[nodiscard]] juce::Rectangle<int> waveArea() const;
    [[nodiscard]] juce::Rectangle<int> overviewArea() const;
    [[nodiscard]] std::int64_t sampleAtX(int x) const;
    [[nodiscard]] double xForSample(std::int64_t sample) const;
    [[nodiscard]] bool selectionVisible() const;

    void notifySelection();
    void repaintPlayhead();
    void updateCursor(juce::Point<int> position);

    std::vector<Lane> lanes_;
    std::vector<juce::Rectangle<int>> laneRects_;
    get_stemmed::TimelineMapping mapping_;

    std::int64_t selectionStart_ = 0;
    std::int64_t selectionEnd_ = 0;
    std::int64_t playhead_ = -1;
    bool loopEnabled_ = false;
    bool dropHighlight_ = false;
    double contextPadSeconds_ = 1.0;
    int gutter_ = 190;
    int hoverEdge_ = 0; // 0 none, 1 start handle, 2 end handle

    DragMode drag_ = DragMode::None;
    std::int64_t anchorSample_ = 0;
    int dragStartX_ = 0;
    double overviewGrabOffset_ = 0.0;
    std::int64_t dragStartSelection_ = 0;
};
