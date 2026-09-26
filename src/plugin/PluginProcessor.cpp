#include "PluginProcessor.h"
#include "PluginEditor.h"

StemEditorAudioProcessor::StemEditorAudioProcessor()
    : juce::AudioProcessor(BusesProperties()
                               .withInput("Input", juce::AudioChannelSet::stereo(), true)
                               .withOutput("Output", juce::AudioChannelSet::stereo(), true)) {}

StemEditorAudioProcessor::~StemEditorAudioProcessor() = default;

void StemEditorAudioProcessor::prepareToPlay(double, int) {
    // Milestone 1 has nothing to prepare: no buffers are allocated per block.
}

void StemEditorAudioProcessor::releaseResources() {}

bool StemEditorAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto& mainIn = layouts.getMainInputChannelSet();
    const auto& mainOut = layouts.getMainOutputChannelSet();

    if (mainIn != mainOut) {
        return false;
    }

    return mainIn == juce::AudioChannelSet::mono() || mainIn == juce::AudioChannelSet::stereo();
}

void StemEditorAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer,
                                            juce::MidiBuffer& midiMessages) {
    juce::ignoreUnused(midiMessages);
    juce::ScopedNoDenormals noDenormals;

    // Pass-through: the input buffer is the output buffer, so only stray channels that have no
    // input behind them need clearing.
    const auto numIn = getTotalNumInputChannels();
    const auto numSamples = buffer.getNumSamples();
    for (int channel = numIn; channel < buffer.getNumChannels(); ++channel) {
        buffer.clear(channel, 0, numSamples);
    }
}

juce::AudioProcessorEditor* StemEditorAudioProcessor::createEditor() {
    return new StemEditorAudioProcessorEditor(*this);
}

void StemEditorAudioProcessor::getStateInformation(juce::MemoryBlock& destData) {
    juce::MemoryOutputStream stream(destData, false);
    stream.writeInt(kStateVersion);
}

void StemEditorAudioProcessor::setStateInformation(const void* data, int sizeInBytes) {
    if (data == nullptr || sizeInBytes < static_cast<int>(sizeof(int))) {
        return;
    }

    juce::MemoryInputStream stream(data, static_cast<size_t>(sizeInBytes), false);
    juce::ignoreUnused(stream.readInt());
}

//==============================================================================
// This creates new instances of the plugin.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new StemEditorAudioProcessor();
}
