#include "PluginEditor.h"

namespace {

const juce::Colour kBackground {0xff14161a};
const juce::Colour kForeground {0xffe6e8eb};
const juce::Colour kMuted {0xff8b929c};
const juce::Colour kAccent {0xff4fb3ff};

} // namespace

StemEditorAudioProcessorEditor::StemEditorAudioProcessorEditor(StemEditorAudioProcessor& processor)
    : juce::AudioProcessorEditor(&processor), processor_(processor) {
    setSize(kDefaultWidth, kDefaultHeight);
    setResizable(false, false);
}

StemEditorAudioProcessorEditor::~StemEditorAudioProcessorEditor() = default;

void StemEditorAudioProcessorEditor::paint(juce::Graphics& g) {
    g.fillAll(kBackground);

    auto bounds = getLocalBounds().reduced(24);

    g.setColour(kForeground);
    g.setFont(juce::Font(juce::FontOptions{22.0f}.withStyle("Bold")));
    g.drawText("StemEditor", bounds.removeFromTop(32), juce::Justification::centredLeft);

    g.setColour(kMuted);
    g.setFont(juce::Font(juce::FontOptions{13.0f}));
    g.drawText("Milestone 1 baseline: pass-through plugin, headless DSP under test.",
               bounds.removeFromTop(22), juce::Justification::centredLeft);

    auto panel = bounds.reduced(0, 16);
    g.setColour(kBackground.brighter(0.12f));
    g.fillRoundedRectangle(panel.toFloat(), 6.0f);

    g.setColour(kAccent.withAlpha(0.55f));
    g.drawRoundedRectangle(panel.toFloat(), 6.0f, 1.0f);

    g.setColour(kMuted);
    g.drawText("Regional waveform editor arrives with the GUI milestone.",
               panel.reduced(16), juce::Justification::centred);
}

void StemEditorAudioProcessorEditor::resized() {}
