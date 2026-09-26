#pragma once

#include "PluginProcessor.h"

#include <juce_gui_basics/juce_gui_basics.h>

// Milestone 1 placeholder editor: proves the editor/plugin wiring and gives pluginval a window
// to open and close. The Edison-style waveform editor replaces this in the GUI milestone.
class StemEditorAudioProcessorEditor final : public juce::AudioProcessorEditor {
public:
    explicit StemEditorAudioProcessorEditor(StemEditorAudioProcessor& processor);
    ~StemEditorAudioProcessorEditor() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    static constexpr int kDefaultWidth = 900;
    static constexpr int kDefaultHeight = 500;

    StemEditorAudioProcessor& processor_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StemEditorAudioProcessorEditor)
};
