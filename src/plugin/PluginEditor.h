#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <memory>

class StemEditorAudioProcessor;

// Milestone 3 diagnostic panel: load a file, pick a model, separate the selection, audition it and
// trim the stems. The Edison-style waveform editor replaces this in Milestone 4.
class StemEditorAudioProcessorEditor final : public juce::AudioProcessorEditor,
                                             private juce::Timer {
public:
    explicit StemEditorAudioProcessorEditor(StemEditorAudioProcessor& processor);
    ~StemEditorAudioProcessorEditor() override;

    void paint(juce::Graphics& graphics) override;
    void resized() override;

private:
    static constexpr std::size_t kStemStrips = 4;

    void timerCallback() override;
    void onLoadClicked();
    void onSeparateClicked();
    void onPlayClicked();
    void onStopClicked();
    void onLoopClicked();
    void updateFromEngine();
    void updateSelectionFromSliders();
    void updateStemNames();

    StemEditorAudioProcessor& processor_;

    juce::TextButton loadButton_{"Load audio..."};
    juce::TextButton separateButton_{"Separate"};
    juce::TextButton playButton_{"Play"};
    juce::TextButton stopButton_{"Stop"};
    juce::ToggleButton loopButton_{"Loop selection"};

    juce::ComboBox modelBox_;
    juce::Label fileLabel_;
    juce::Label statusLabel_;
    juce::Label selectionLabel_;

    juce::Slider startSlider_{juce::Slider::LinearBar, juce::Slider::TextBoxRight};
    juce::Slider endSlider_{juce::Slider::LinearBar, juce::Slider::TextBoxRight};

    double progressValue_ = 0.0;
    juce::ProgressBar progressBar_{progressValue_};

    struct StemStrip {
        juce::Label name;
        juce::Slider gain{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
        juce::ToggleButton mute{"M"};
        juce::ToggleButton solo{"S"};
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> gainAttachment;
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> muteAttachment;
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> soloAttachment;
    };

    std::array<StemStrip, kStemStrips> strips_{};

    std::unique_ptr<juce::FileChooser> chooser_;
    double loadedDurationSeconds_ = 0.0;
    juce::String shownFile_;
    juce::String shownStatus_;
    bool adjustingSliders_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StemEditorAudioProcessorEditor)
};
