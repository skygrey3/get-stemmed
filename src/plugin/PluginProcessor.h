#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

// Milestone 1 baseline: a pass-through processor whose only job is to prove the whole build,
// pluginval and copy-to-staging chain works. The separation worker, the region editor state and
// the stem buffers arrive in the next milestones.
//
// Real-time rules (see AGENTS.md): processBlock allocates nothing, locks nothing, touches no
// files, and runs no inference.
class StemEditorAudioProcessor final : public juce::AudioProcessor {
public:
    StemEditorAudioProcessor();
    ~StemEditorAudioProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "StemEditor"; }

    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

private:
    static constexpr int kStateVersion = 1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StemEditorAudioProcessor)
};
