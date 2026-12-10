#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "GetStemmedTheme.h"
#include "WaveformView.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

class GetStemmedAudioProcessor;

// A drag grip that starts one OS drag per gesture, and only after the pointer moves 5 pixels. A plain
// click fires onClick instead, so a user that taps the handle gets a hint and loses nothing.
class StemDragHandle final : public juce::Component, public juce::SettableTooltipClient {
public:
    StemDragHandle() {
        // A standard four-way move cursor costs nothing to create. The hand image cursor costs
        // about 100 ms on Windows, and an editor open would pay it every time.
        setMouseCursor(juce::MouseCursor::UpDownLeftRightResizeCursor);
        setText("DRAG");
    }

    std::function<void()> onDragStart;
    std::function<void()> onClick;

    void setText(const juce::String& text) {
        if (text == text_) {
            return;
        }
        text_ = text;
        repaint();
    }

    // The grip takes the lane colour, so a strip reads as one row, not four buttons.
    void setAccent(juce::Colour colour) {
        if (colour == accent_) {
            return;
        }
        accent_ = colour;
        repaint();
    }

    // Available means "this grip can start a drag". It also picks the paint, so a grip with nothing
    // to hand over never looks enabled.
    void setAvailable(bool available) {
        if (available == available_ && isEnabled() == available) {
            return;
        }
        available_ = available;
        setEnabled(available);
        repaint();
    }

    void setTextSize(float size) {
        if (juce::approximatelyEqual(size, textSize_)) {
            return;
        }
        textSize_ = size;
        repaint();
    }

    void paint(juce::Graphics& graphics) override {
        const bool active = available_;
        auto area = getLocalBounds().toFloat().reduced(1.0f);

        graphics.setColour(armed_ || (hover_ && active) ? get_stemmed::theme::accentDim
                                                        : get_stemmed::theme::panelAlt);
        graphics.fillRoundedRectangle(area, 3.0f);
        graphics.setColour(active ? get_stemmed::theme::outline
                                  : get_stemmed::theme::outline.withAlpha(0.6f));
        graphics.drawRoundedRectangle(area, 3.0f, 1.0f);

        // Grip dots on the left edge: the same shape a user grabs everywhere else in a DAW.
        const bool showGrip = area.getWidth() > 32.0f;
        if (showGrip) {
            graphics.setColour(active ? accent_ : accent_.withAlpha(0.35f));
            const auto centreY = area.getCentreY();
            for (int row = -1; row <= 1; ++row) {
                graphics.fillEllipse(area.getX() + 5.0f, centreY + row * 3.0f - 1.0f, 2.0f, 2.0f);
            }
        }

        graphics.setColour(active ? get_stemmed::theme::text
                                  : get_stemmed::theme::dimText.withAlpha(0.45f));
        graphics.setFont(juce::FontOptions(textSize_).withStyle("Bold"));
        graphics.drawText(text_, getLocalBounds().withTrimmedLeft(showGrip ? 12 : 0),
                          juce::Justification::centred, true);
    }

    void mouseEnter(const juce::MouseEvent&) override {
        hover_ = true;
        repaint();
    }
    void mouseExit(const juce::MouseEvent&) override {
        hover_ = false;
        repaint();
    }
    void mouseDown(const juce::MouseEvent&) override { armed_ = false; }
    void mouseDrag(const juce::MouseEvent& event) override {
        if (armed_ || !available_ || event.getDistanceFromDragStart() < 5) {
            return;
        }
        armed_ = true; // one OS drag per gesture
        if (onDragStart) {
            onDragStart();
        }
    }
    void mouseUp(const juce::MouseEvent&) override {
        const bool wasClick = !armed_;
        armed_ = false;
        repaint();
        if (wasClick && available_ && onClick) {
            onClick();
        }
    }

private:
    juce::String text_{"DRAG"};
    juce::Colour accent_{get_stemmed::theme::accent};
    float textSize_ = 11.0f;
    bool available_ = true;
    bool armed_ = false;
    bool hover_ = false;
};

// The shortcut help at the bottom left. It carries the same text as a tooltip and as a hint, so a
// user who never hovers still finds the shortcuts with one click.
class HelpBadge final : public juce::Button {
public:
    HelpBadge() : juce::Button("Shortcuts") {
        setTooltip("Space: play/stop. Mouse wheel: zoom. Shift+drag: pan. Double-click: fit.");
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    void paintButton(juce::Graphics& graphics, bool highlighted, bool down) override {
        auto area = getLocalBounds().toFloat().reduced(1.0f);
        const auto hot = highlighted || down;

        graphics.setColour(hot ? get_stemmed::theme::outline : get_stemmed::theme::panelAlt);
        graphics.fillEllipse(area);
        graphics.setColour(get_stemmed::theme::outline);
        graphics.drawEllipse(area, 1.0f);

        graphics.setColour(hot ? get_stemmed::theme::text : get_stemmed::theme::dimText);
        graphics.setFont(juce::FontOptions(11.0f).withStyle("Bold"));
        graphics.drawText("?", getLocalBounds(), juce::Justification::centred, false);
    }
};

// Edison-style editor: toolbar, stacked waveform lanes, per-stem mixer strips and drag-out handles.
class GetStemmedAudioProcessorEditor final : public juce::AudioProcessorEditor,
                                             public juce::DragAndDropContainer,
                                             public juce::FileDragAndDropTarget,
                                             private juce::Timer {
public:
    explicit GetStemmedAudioProcessorEditor(GetStemmedAudioProcessor& processor);
    ~GetStemmedAudioProcessorEditor() override;

    void paint(juce::Graphics& graphics) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    void mouseDown(const juce::MouseEvent& event) override;

    // juce::FileDragAndDropTarget
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    struct StemStrip {
        juce::Slider gain;
        juce::TextButton mute{"M"};
        juce::TextButton solo{"S"};
        juce::TextButton exportToggle{"EXP"};
        std::unique_ptr<StemDragHandle> drag;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> gainAttachment;
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> muteAttachment;
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> soloAttachment;
    };

    void timerCallback() override;
    void updateFromEngine();
    void refreshDocument();
    void layoutStrips();
    void installStrips();

    void onLoadClicked();
    void onSeparateClicked();
    void onPlayStopClicked();
    void onLoopClicked();
    void togglePlay();
    void startDrag(int stemIndex); // -1 = every checked stem of the last separation
    void onSaveSelectedClicked();
    void refreshExportMask();
    void showHint(const juce::String& text);
    [[nodiscard]] std::vector<juce::File> selectedExportFiles() const;
    [[nodiscard]] bool isSessionFile(const juce::String& path) const;

    [[nodiscard]] juce::String statusText() const;
    [[nodiscard]] juce::Colour statusColour() const;

    GetStemmedAudioProcessor& processor_;
    GetStemmedLookAndFeel lookAndFeel_;

    // The plugin build resizes from its own corner, so its limits never reach the host.
    juce::ComponentBoundsConstrainer pluginConstrainer_;
    std::unique_ptr<juce::ResizableCornerComponent> pluginCorner_;

    juce::TextButton loadButton_{"Load"};
    juce::TextButton separateButton_{"Separate"};
    juce::TextButton playButton_{"Play"};
    juce::TextButton stopButton_{"Stop"};
    juce::TextButton loopButton_{"Loop"};
    StemDragHandle dragSelectedHandle_;
    HelpBadge helpBadge_;
    juce::TextButton saveSelectedButton_{"Save Selected..."};

    juce::ComboBox modelBox_;
    juce::ComboBox formatBox_;
    juce::Label statusLabel_;
    juce::Label backendLabel_;

    double progressValue_ = 0.0;
    juce::ProgressBar progressBar_{progressValue_};

    WaveformView waveform_;
    std::array<StemStrip, 4> strips_{};
    std::unique_ptr<juce::FileChooser> chooser_;
    juce::TooltipWindow tooltipWindow_{this, 300};

    // Painted between the file group and the transport group. Zero means the row is too narrow.
    float dividerX_ = 0.0f;

    // True while this editor runs an external drag. A drop that lands back on our own window must
    // not reload the song that is currently open.
    bool externalDragInProgress_ = false;
    juce::String hint_;
    juce::int64 hintUntilMs_ = 0;

    std::uint64_t shownRevision_ = 0;
    std::shared_ptr<const get_stemmed::AudioBuffer> shownMix_;
    std::vector<std::shared_ptr<const get_stemmed::AudioBuffer>> shownStems_;
    juce::String shownStatus_;
    juce::String shownFile_;
    juce::String shownBackend_;

#if !defined(NDEBUG)
    // Debug-only UI smoke hook: with GET_STEMMED_AUTOPLAY=1 the transport starts by itself once a
    // clip is loaded, so an automated screenshot pass can verify the playhead and the transport
    // without synthesising clicks. Release builds are inert.
    bool autoplayDone_ = false;
    int autoplayTicks_ = 0;
#endif

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GetStemmedAudioProcessorEditor)
};
