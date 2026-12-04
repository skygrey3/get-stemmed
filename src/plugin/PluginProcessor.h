#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include "StemWorkerThread.h"

#include <dsp_core/AuditionTransport.h>
#include <dsp_core/PlaybackSnapshot.h>
#include <dsp_core/SnapshotExchange.h>
#include <inference/StemEngine.h>

#include <atomic>
#include <memory>
#include <string>

// Milestone 3: the real-time engine. processBlock only reads preallocated snapshot buffers chosen
// through a lock-free exchange; decoding, model warm-up, inference and export all happen on the
// worker thread. The editor is a diagnostic panel for now (Milestone 4 brings the waveform UI).
//
// Real-time rules (see AGENTS.md): processBlock allocates nothing, locks nothing, touches no files,
// runs no inference, and never destroys a retired buffer.
class StemEditorAudioProcessor final : public juce::AudioProcessor {
public:
    static constexpr int kMaxStems = 4;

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

    // ---- editor-facing API (message thread) --------------------------------------------------
    juce::AudioProcessorValueTreeState& parameters() noexcept { return parameters_; }

    void loadFileAsync(const juce::File& file);
    void separateSelection(stem_editor::SelectionRange range);
    void playSelection(bool loop);
    void stopPlayback();
    void setLoop(bool enabled, stem_editor::SelectionRange range);

    [[nodiscard]] stem_editor::StemEngine& engine() noexcept { return *engine_; }
    [[nodiscard]] stem_editor::AuditionTransport& transport() noexcept { return transport_; }
    [[nodiscard]] juce::String currentFile() const;
    [[nodiscard]] juce::String currentModelId() const;
    void setCurrentModelId(const juce::String& modelId);
    [[nodiscard]] stem_editor::SelectionRange selection() const noexcept;
    void setSelection(stem_editor::SelectionRange range) noexcept;
    [[nodiscard]] bool loopEnabled() const noexcept { return loopEnabled_.load(); }

private:
    static constexpr int kStateVersion = 2;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    static juce::String parameterId(int stemIndex, const char* suffix);

    stem_editor::StemEngine::Options makeEngineOptions();

    juce::AudioProcessorValueTreeState parameters_;

    // Declared before the engine and the transport: both hold a reference/pointer into it, and it
    // must outlive them.
    stem_editor::SnapshotExchange<stem_editor::PlaybackSnapshot> exchange_;

    juce::AudioFormatManager formats_;
    stem_editor::StemMixControls mixControls_;
    stem_editor::AuditionTransport transport_;

    std::unique_ptr<stem_editor::StemEngine> engine_;
    std::unique_ptr<StemWorkerThread> worker_;

    mutable juce::CriticalSection stateLock_;
    juce::String currentFile_;
    juce::String currentModel_{"htdemucs"};

    std::atomic<std::int64_t> selectionStart_{0};
    std::atomic<std::int64_t> selectionEnd_{0};
    std::atomic<bool> loopEnabled_{false};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StemEditorAudioProcessor)
};
