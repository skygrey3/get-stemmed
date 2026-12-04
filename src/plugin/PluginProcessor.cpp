#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <dsp_core/AppPaths.h>
#include <inference/ModelCatalog.h>
#include <inference/StemsCppSeparator.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>

namespace {

// The snapshot holds one full-length buffer per stem plus the mix, and a swap needs two copies in
// flight, so the clip budget is deliberately conservative for Milestone 3.
constexpr std::int64_t kMaxClipFrames = 5 * 60 * 48000; // five minutes at 48 kHz

juce::String toJuceString(const std::filesystem::path& path) {
    const auto wide = path.wstring();
    return juce::String(wide.c_str());
}

std::filesystem::path toPath(const juce::String& text) {
    return std::filesystem::path(text.toWideCharPointer());
}

} // namespace

juce::String StemEditorAudioProcessor::parameterId(int stemIndex, const char* suffix) {
    return "stem" + juce::String(stemIndex + 1) + "_" + suffix;
}

juce::AudioProcessorValueTreeState::ParameterLayout
StemEditorAudioProcessor::createParameterLayout() {
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    for (int stem = 0; stem < kMaxStems; ++stem) {
        const auto number = juce::String(stem + 1);

        layout.add(std::make_unique<juce::AudioParameterFloat>(
            parameterId(stem, "gain"), "Stem " + number + " Gain",
            juce::NormalisableRange<float>(0.0f, 2.0f, 0.001f), 1.0f));

        layout.add(std::make_unique<juce::AudioParameterBool>(parameterId(stem, "mute"),
                                                              "Stem " + number + " Mute", false));

        layout.add(std::make_unique<juce::AudioParameterBool>(parameterId(stem, "solo"),
                                                              "Stem " + number + " Solo", false));
    }

    return layout;
}

StemEditorAudioProcessor::StemEditorAudioProcessor()
    : juce::AudioProcessor(BusesProperties()
                               .withInput("Input", juce::AudioChannelSet::stereo(), true)
                               .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      parameters_(*this, nullptr, "PARAMETERS", createParameterLayout()),
      transport_(exchange_) {
    formats_.registerBasicFormats();

    for (int stem = 0; stem < kMaxStems; ++stem) {
        mixControls_.set(stem, parameters_.getRawParameterValue(parameterId(stem, "gain")),
                         parameters_.getRawParameterValue(parameterId(stem, "mute")),
                         parameters_.getRawParameterValue(parameterId(stem, "solo")));
    }
    transport_.setMixControls(&mixControls_);

    engine_ = std::make_unique<stem_editor::StemEngine>(exchange_, makeEngineOptions());
    worker_ = std::make_unique<StemWorkerThread>(*engine_);
    worker_->startThread(juce::Thread::Priority::normal);

#if !defined(NDEBUG)
    // Debug-only teardown probe: with STEM_EDITOR_AUTOLOAD_WAV set, the plugin starts decoding (and
    // warming the model) the moment it is created, so pluginval's create/destroy and editor
    // open/close loops tear down a busy worker. Release builds and normal runs are inert.
    if (const char* autoload = std::getenv("STEM_EDITOR_AUTOLOAD_WAV");
        autoload != nullptr && *autoload != '\0') {
        loadFileAsync(juce::File(juce::String::fromUTF8(autoload)));
    }
#endif
}

StemEditorAudioProcessor::~StemEditorAudioProcessor() {
    // Order matters: cancel, then wait for the worker (never kill it mid-inference), then release
    // the model on the thread that created it, then let the snapshots go now that audio has stopped.
    if (engine_ != nullptr) {
        engine_->requestShutdown();
    }
    if (worker_ != nullptr) {
        worker_->stopThread(-1);
        worker_.reset();
    }
    engine_.reset();
    exchange_.reset();
}

stem_editor::StemEngine::Options StemEditorAudioProcessor::makeEngineOptions() {
    stem_editor::StemEngine::Options options;

    options.decode = [this](const std::filesystem::path& path, stem_editor::AudioBuffer& out,
                            std::string& error) {
        std::unique_ptr<juce::AudioFormatReader> reader(
            formats_.createReaderFor(juce::File(toJuceString(path))));
        if (reader == nullptr) {
            error = "unsupported or unreadable audio file";
            return false;
        }

        const auto frames = static_cast<std::int64_t>(reader->lengthInSamples);
        if (frames <= 0) {
            error = "the file contains no audio";
            return false;
        }

        const auto channels = static_cast<int>(std::min<unsigned>(2u, reader->numChannels));
        const auto rate = reader->sampleRate;
        out.resize(channels, frames, rate);

        constexpr int kChunkFrames = 65536;
        juce::AudioBuffer<float> block(channels, kChunkFrames);

        std::int64_t done = 0;
        while (done < frames) {
            const auto count = static_cast<int>(
                std::min<std::int64_t>(kChunkFrames, frames - done));
            if (!reader->read(&block, 0, count, done, true, true)) {
                error = "the file could not be decoded completely";
                out = {};
                return false;
            }
            for (int c = 0; c < channels; ++c) {
                std::copy_n(block.getReadPointer(c), static_cast<std::size_t>(count),
                            out.channelData(c) + done);
            }
            done += count;
        }

        return true;
    };

    options.createSeparator = [](std::string_view modelId,
                                 std::string& error) -> std::unique_ptr<stem_editor::IStemSeparator> {
        return stem_editor::openModel(std::string(modelId), stem_editor::StemsDevice::Auto, error);
    };

    options.exportRoot = stem_editor::getTempExportDirectory();
    options.sessionLabel = "StemEditor";
    options.defaultModelId = currentModelId().toStdString();
    options.maxClipSamples = kMaxClipFrames;

    return options;
}

void StemEditorAudioProcessor::prepareToPlay(double sampleRate, int /*samplesPerBlock*/) {
    transport_.prepare(sampleRate);
    if (engine_ != nullptr) {
        engine_->setHostSampleRate(sampleRate);
    }
}

void StemEditorAudioProcessor::releaseResources() {
    // Nothing per-block is allocated, so nothing has to be released between hosts.
}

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

    transport_.process(buffer.getArrayOfReadPointers(), getTotalNumInputChannels(),
                       buffer.getArrayOfWritePointers(), getTotalNumOutputChannels(),
                       buffer.getNumSamples());
}

juce::AudioProcessorEditor* StemEditorAudioProcessor::createEditor() {
    return new StemEditorAudioProcessorEditor(*this);
}

void StemEditorAudioProcessor::getStateInformation(juce::MemoryBlock& destData) {
    auto state = parameters_.copyState();
    state.setProperty("stateVersion", kStateVersion, nullptr);

    {
        const juce::ScopedLock lock(stateLock_);
        state.setProperty("file", currentFile_, nullptr);
        state.setProperty("model", currentModel_, nullptr);
    }

    state.setProperty("selStart", static_cast<juce::int64>(selectionStart_.load()), nullptr);
    state.setProperty("selEnd", static_cast<juce::int64>(selectionEnd_.load()), nullptr);
    state.setProperty("loop", loopEnabled_.load(), nullptr);

    if (auto xml = state.createXml()) {
        copyXmlToBinary(*xml, destData);
    }
}

void StemEditorAudioProcessor::setStateInformation(const void* data, int sizeInBytes) {
    auto xml = getXmlFromBinary(data, sizeInBytes);
    if (xml == nullptr) {
        return;
    }

    parameters_.replaceState(juce::ValueTree::fromXml(*xml));

    const auto file = xml->getStringAttribute("file");
    const auto model = xml->getStringAttribute("model");

    {
        const juce::ScopedLock lock(stateLock_);
        if (model.isNotEmpty()) {
            currentModel_ = model;
        }
    }

    selectionStart_.store(static_cast<std::int64_t>(xml->getStringAttribute("selStart").getLargeIntValue()));
    selectionEnd_.store(static_cast<std::int64_t>(xml->getStringAttribute("selEnd").getLargeIntValue()));
    loopEnabled_.store(xml->getBoolAttribute("loop", false));

    bool isNewFile = false;
    {
        const juce::ScopedLock lock(stateLock_);
        isNewFile = file.isNotEmpty() && file != currentFile_;
        if (isNewFile) {
            currentFile_ = file;
        }
    }
    if (isNewFile) {
        loadFileAsync(juce::File(file));
    }
}

void StemEditorAudioProcessor::loadFileAsync(const juce::File& file) {
    {
        const juce::ScopedLock lock(stateLock_);
        currentFile_ = file.getFullPathName();
    }

    selectionStart_.store(0);
    selectionEnd_.store(0);
    loopEnabled_.store(false);

    engine_->requestLoadFile(toPath(file.getFullPathName()));
}

void StemEditorAudioProcessor::separateSelection(stem_editor::SelectionRange range) {
    const auto length = engine_->sourceLength();
    if (length <= 0) {
        return;
    }

    range.start = juce::jlimit<std::int64_t>(0, length, range.start);
    range.end = juce::jlimit<std::int64_t>(0, length, range.end);
    if (range.end <= range.start) {
        return;
    }

    setSelection(range);
    engine_->requestSeparate(currentModelId().toStdString(), range);
}

void StemEditorAudioProcessor::playSelection(bool loop) {
    auto range = selection();
    const auto length = engine_->sourceLength();
    if (length <= 0) {
        return;
    }

    if (range.end <= range.start || range.end > length) {
        range = stem_editor::SelectionRange{0, length};
    }

    setLoop(loop, range);
    transport_.play(range.start);
}

void StemEditorAudioProcessor::stopPlayback() {
    transport_.stop();
}

void StemEditorAudioProcessor::setLoop(bool enabled, stem_editor::SelectionRange range) {
    loopEnabled_.store(enabled);
    transport_.setLoop(enabled, range.start, range.end);
}

juce::String StemEditorAudioProcessor::currentFile() const {
    const juce::ScopedLock lock(stateLock_);
    return currentFile_;
}

juce::String StemEditorAudioProcessor::currentModelId() const {
    const juce::ScopedLock lock(stateLock_);
    return currentModel_;
}

void StemEditorAudioProcessor::setCurrentModelId(const juce::String& modelId) {
    const juce::ScopedLock lock(stateLock_);
    currentModel_ = modelId;
}

stem_editor::SelectionRange StemEditorAudioProcessor::selection() const noexcept {
    return stem_editor::SelectionRange{selectionStart_.load(), selectionEnd_.load()};
}

void StemEditorAudioProcessor::setSelection(stem_editor::SelectionRange range) noexcept {
    selectionStart_.store(range.start);
    selectionEnd_.store(range.end);
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new StemEditorAudioProcessor();
}
