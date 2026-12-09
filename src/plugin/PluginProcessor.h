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

// The real-time engine. processBlock only reads preallocated snapshot buffers, and it finds the
// current one through a lock-free exchange. Decoding, model warm-up, inference and export run on the
// worker thread.
//
// Real-time rules (see AGENTS.md): processBlock allocates nothing, locks nothing, touches no files,
// runs no inference, and never destroys a retired buffer.
class GetStemmedAudioProcessor final : public juce::AudioProcessor,
                                       private juce::AudioProcessorValueTreeState::Listener,
                                       private juce::AsyncUpdater {
public:
    static constexpr int kMaxStems = 4;

    GetStemmedAudioProcessor();
    ~GetStemmedAudioProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "GetStemmed"; }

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
    void separateSelection(get_stemmed::SelectionRange range);
    void playSelection(bool loop);
    void stopPlayback();
    void setLoop(bool enabled, get_stemmed::SelectionRange range);

    [[nodiscard]] get_stemmed::StemEngine& engine() noexcept { return *engine_; }
    [[nodiscard]] get_stemmed::AuditionTransport& transport() noexcept { return transport_; }
    [[nodiscard]] juce::String currentFile() const;
    [[nodiscard]] juce::String currentModelId() const;
    void setCurrentModelId(const juce::String& modelId);
    [[nodiscard]] get_stemmed::SelectionRange selection() const noexcept;
    void setSelection(get_stemmed::SelectionRange range) noexcept;
    [[nodiscard]] bool loopEnabled() const noexcept { return loopEnabled_.load(); }

    // ---- export (message thread) -------------------------------------------------------------
    static constexpr int kExportFormatChoices = 6;
    static juce::String exportFormatName(int choice);

    [[nodiscard]] int exportFormatChoice() const;
    void setExportFormatChoice(int choice);

    // Bit i set = stem i is written/dragged. Survives save/load through the state tree.
    [[nodiscard]] unsigned stemExportMask() const noexcept {
        return exportMask_.load(std::memory_order_acquire);
    }
    void setStemExportMask(unsigned mask);

    // Copies the already-exported files of the masked stems into `destination`. Returns how many
    // files were written. `error` explains a failure.
    int saveSelectedStems(const juce::File& destination, juce::String& error);

private:
    static constexpr int kStateVersion = 2;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    static juce::String parameterId(int stemIndex, const char* suffix);

    get_stemmed::StemEngine::Options makeEngineOptions();

    void parameterChanged(const juce::String& parameterID, float newValue) override;
    // Host automation calls parameterChanged on the audio thread, so the export format is handed to
    // the engine here, on the message thread, instead.
    void handleAsyncUpdate() override;

    juce::AudioProcessorValueTreeState parameters_;

    // Declared before the engine and the transport: both hold a reference/pointer into it, and it
    // must outlive them.
    get_stemmed::SnapshotExchange<get_stemmed::PlaybackSnapshot> exchange_;

    juce::AudioFormatManager formats_;
    get_stemmed::StemMixControls mixControls_;
    get_stemmed::AuditionTransport transport_;

    std::unique_ptr<get_stemmed::StemEngine> engine_;
    std::unique_ptr<StemWorkerThread> worker_;

    mutable juce::CriticalSection stateLock_;
    juce::String currentFile_;
    juce::String currentModel_{"htdemucs"};

    std::atomic<std::int64_t> selectionStart_{0};
    std::atomic<std::int64_t> selectionEnd_{0};
    std::atomic<bool> loopEnabled_{false};
    std::atomic<unsigned> exportMask_{0xFFFFu};
    std::atomic<bool> exportWatchAttached_{false};
    std::atomic<int> pendingExportFormat_{-1};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GetStemmedAudioProcessor)
};
