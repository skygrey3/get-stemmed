#include "PluginProcessor.h"
#include "PluginEditor.h"

#include "DecodeAudio.h"
#include "EncodeAudio.h"

#include <dsp_core/AppPaths.h>
#include <inference/ModelCatalog.h>
#include <inference/StemsCppSeparator.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>

namespace {

// Half of the free RAM goes to the clip. The rest stays free for the host DAW, the model and the
// stem buffers that appear after a separation.
constexpr double kMemoryHeadroom = 0.5;

juce::String toJuceString(const std::filesystem::path& path) {
    const auto wide = path.wstring();
    return juce::String(wide.c_str());
}

std::filesystem::path toPath(const juce::String& text) {
    return std::filesystem::path(text.toWideCharPointer());
}

} // namespace

juce::String GetStemmedAudioProcessor::parameterId(int stemIndex, const char* suffix) {
    return "stem" + juce::String(stemIndex + 1) + "_" + suffix;
}

juce::AudioProcessorValueTreeState::ParameterLayout
GetStemmedAudioProcessor::createParameterLayout() {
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

    juce::StringArray formatItems;
    for (int i = 0; i < kExportFormatChoices; ++i) {
        formatItems.add(exportFormatName(i));
    }
    layout.add(std::make_unique<juce::AudioParameterChoice>("exportFormat", "Export Format",
                                                           formatItems, 0));

    return layout;
}

juce::String GetStemmedAudioProcessor::exportFormatName(int choice) {
    const auto clamped =
        std::clamp(choice, 0, kExportFormatChoices - 1);
    return get_stemmed::exportFormatLabel(static_cast<get_stemmed::ExportFormat>(clamped));
}

int GetStemmedAudioProcessor::exportFormatChoice() const {
    if (auto* value = parameters_.getRawParameterValue("exportFormat")) {
        return static_cast<int>(value->load(std::memory_order_relaxed));
    }
    return 0;
}

void GetStemmedAudioProcessor::setExportFormatChoice(int choice) {
    parameters_.getParameterAsValue("exportFormat") =
        std::clamp(choice, 0, kExportFormatChoices - 1);
}

void GetStemmedAudioProcessor::parameterChanged(const juce::String& parameterID, float newValue) {
    if (parameterID != "exportFormat") {
        return;
    }

    // Audio thread when the host automates it: no locks, no engine calls here.
    pendingExportFormat_.store(static_cast<int>(newValue), std::memory_order_release);
    triggerAsyncUpdate();
}

void GetStemmedAudioProcessor::handleAsyncUpdate() {
    const auto format = pendingExportFormat_.exchange(-1, std::memory_order_acq_rel);
    if (format >= 0 && engine_ != nullptr) {
        engine_->setExportFormat(static_cast<get_stemmed::ExportFormat>(format));
    }
}

void GetStemmedAudioProcessor::setStemExportMask(unsigned mask) {
    if (exportMask_.exchange(mask, std::memory_order_acq_rel) == mask) {
        return;
    }
    if (engine_ != nullptr) {
        engine_->setExportMask(mask);
    }
}

int GetStemmedAudioProcessor::saveSelectedStems(const juce::File& destination,
                                                juce::String& error) {
    error.clear();

    if (!destination.isDirectory() && !destination.createDirectory()) {
        error = "could not create " + destination.getFullPathName();
        return 0;
    }

    const auto exports = engine_->stemExports();
    const auto mask = stemExportMask();

    int saved = 0;
    for (std::size_t i = 0; i < exports.size(); ++i) {
        if (((mask >> i) & 1u) == 0u || exports[i].empty()) {
            continue;
        }

        const juce::File source(juce::String(exports[i].wstring().c_str()));
        if (!source.existsAsFile()) {
            continue;
        }

        const auto target = destination.getChildFile(source.getFileName());
        if (!source.copyFileTo(target)) {
            error = "could not copy " + source.getFileName();
            return saved;
        }
        ++saved;
    }

    if (saved == 0) {
        error = "no exported stems to save yet";
    }
    return saved;
}

GetStemmedAudioProcessor::GetStemmedAudioProcessor()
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

    engine_ = std::make_unique<get_stemmed::StemEngine>(exchange_, makeEngineOptions());
    engine_->setExportMask(exportMask_.load(std::memory_order_acquire));
    engine_->setExportFormat(
        static_cast<get_stemmed::ExportFormat>(exportFormatChoice()));
    parameters_.addParameterListener("exportFormat", this);
    exportWatchAttached_ = true;

    worker_ = std::make_unique<StemWorkerThread>(*engine_);
    worker_->startThread(juce::Thread::Priority::normal);

#if !defined(NDEBUG)
    // Debug-only teardown probe: with GET_STEMMED_AUTOLOAD_WAV set, the plugin starts decoding (and
    // warming the model) the moment it is created, so pluginval's create/destroy and editor
    // open/close loops tear down a busy worker. Release builds and normal runs are inert.
    const auto autoload =
        juce::SystemStats::getEnvironmentVariable("GET_STEMMED_AUTOLOAD_WAV", {});
    if (autoload.isNotEmpty()) {
        loadFileAsync(juce::File(autoload));
    }
#endif
}

GetStemmedAudioProcessor::~GetStemmedAudioProcessor() {
    // Order matters: cancel, then wait for the worker (never kill it mid-inference), then release
    // the model on the thread that created it, then let the snapshots go now that audio has stopped.
    if (exportWatchAttached_.load(std::memory_order_acquire)) {
        parameters_.removeParameterListener("exportFormat", this);
        exportWatchAttached_.store(false, std::memory_order_release);
    }
    cancelPendingUpdate();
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

get_stemmed::StemEngine::Options GetStemmedAudioProcessor::makeEngineOptions() {
    get_stemmed::StemEngine::Options options;

    options.decode = [this](const std::filesystem::path& path, get_stemmed::AudioBuffer& out,
                            std::string& error) {
        std::unique_ptr<juce::AudioFormatReader> reader(
            formats_.createReaderFor(juce::File(toJuceString(path))));
        if (reader == nullptr) {
            error = "unsupported or unreadable audio file";
            return false;
        }

        // MP3 reports an estimated length, so the decoder tolerates a short read instead of
        // demanding exactly lengthInSamples frames (see DecodeAudio.h). The frame limit comes from
        // the free RAM, and a clip that passes it is rejected, never trimmed.
        const auto free = get_stemmed::querySystemMemory().availableBytes;
        const auto budget = get_stemmed::usableBytes(free, kMemoryHeadroom);
        const auto frameLimit =
            budget > 0 ? budget / static_cast<std::int64_t>(sizeof(float) * 2) : 0;

        return get_stemmed::plugin::decodeAudioFile(*reader, out, error, 2, frameLimit, free);
    };

    options.createSeparator = [](std::string_view modelId,
                                 std::string& error) -> std::unique_ptr<get_stemmed::IStemSeparator> {
        return get_stemmed::openModel(std::string(modelId), get_stemmed::StemsDevice::Auto, error);
    };

    options.exportRoot = get_stemmed::getTempExportDirectory();
    options.sessionLabel = "GetStemmed";
    options.defaultModelId = currentModelId().toStdString();
    options.availableMemoryBytes = [] { return get_stemmed::querySystemMemory().availableBytes; };
    options.memoryHeadroomFraction = kMemoryHeadroom;
    options.exportFormat =
        static_cast<get_stemmed::ExportFormat>(exportFormatChoice());
    options.exportMask = exportMask_.load(std::memory_order_acquire);

    // FLAC and Ogg go through JUCE (in EncodeAudio.h) so inference/ stays JUCE-free.
    options.encode = [](const std::filesystem::path& path, const get_stemmed::AudioView& audio,
                        get_stemmed::ExportFormat format, std::string& error) {
        return get_stemmed::plugin::encodeAudioFile(path, audio, format, error);
    };

    return options;
}

void GetStemmedAudioProcessor::prepareToPlay(double sampleRate, int /*samplesPerBlock*/) {
    transport_.prepare(sampleRate);
    if (engine_ != nullptr) {
        engine_->setHostSampleRate(sampleRate);
    }
}

void GetStemmedAudioProcessor::releaseResources() {
    // Nothing per-block is allocated, so nothing has to be released between hosts.
}

bool GetStemmedAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto& mainIn = layouts.getMainInputChannelSet();
    const auto& mainOut = layouts.getMainOutputChannelSet();

    if (mainIn != mainOut) {
        return false;
    }

    return mainIn == juce::AudioChannelSet::mono() || mainIn == juce::AudioChannelSet::stereo();
}

void GetStemmedAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer,
                                            juce::MidiBuffer& midiMessages) {
    juce::ignoreUnused(midiMessages);
    juce::ScopedNoDenormals noDenormals;

    transport_.process(buffer.getArrayOfReadPointers(), getTotalNumInputChannels(),
                       buffer.getArrayOfWritePointers(), getTotalNumOutputChannels(),
                       buffer.getNumSamples());
}

juce::AudioProcessorEditor* GetStemmedAudioProcessor::createEditor() {
    return new GetStemmedAudioProcessorEditor(*this);
}

void GetStemmedAudioProcessor::getStateInformation(juce::MemoryBlock& destData) {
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
    state.setProperty("exportMask", static_cast<int>(stemExportMask()), nullptr);

    if (auto xml = state.createXml()) {
        copyXmlToBinary(*xml, destData);
    }
}

void GetStemmedAudioProcessor::setStateInformation(const void* data, int sizeInBytes) {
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

    if (xml->hasAttribute("exportMask")) {
        setStemExportMask(static_cast<unsigned>(xml->getIntAttribute("exportMask", 0xFFFF)));
    }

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

void GetStemmedAudioProcessor::loadFileAsync(const juce::File& file) {
    {
        const juce::ScopedLock lock(stateLock_);
        currentFile_ = file.getFullPathName();
    }

    selectionStart_.store(0);
    selectionEnd_.store(0);
    loopEnabled_.store(false);

    engine_->requestLoadFile(toPath(file.getFullPathName()));
}

void GetStemmedAudioProcessor::separateSelection(get_stemmed::SelectionRange range) {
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

void GetStemmedAudioProcessor::playSelection(bool loop) {
    auto range = selection();
    const auto length = engine_->sourceLength();
    if (length <= 0) {
        return;
    }

    if (range.end <= range.start || range.end > length) {
        range = get_stemmed::SelectionRange{0, length};
    }

    setLoop(loop, range);
    transport_.play(range.start);
}

void GetStemmedAudioProcessor::stopPlayback() {
    transport_.stop();
}

void GetStemmedAudioProcessor::setLoop(bool enabled, get_stemmed::SelectionRange range) {
    loopEnabled_.store(enabled);
    transport_.setLoop(enabled, range.start, range.end);
}

juce::String GetStemmedAudioProcessor::currentFile() const {
    const juce::ScopedLock lock(stateLock_);
    return currentFile_;
}

juce::String GetStemmedAudioProcessor::currentModelId() const {
    const juce::ScopedLock lock(stateLock_);
    return currentModel_;
}

void GetStemmedAudioProcessor::setCurrentModelId(const juce::String& modelId) {
    const juce::ScopedLock lock(stateLock_);
    currentModel_ = modelId;
}

get_stemmed::SelectionRange GetStemmedAudioProcessor::selection() const noexcept {
    return get_stemmed::SelectionRange{selectionStart_.load(), selectionEnd_.load()};
}

void GetStemmedAudioProcessor::setSelection(get_stemmed::SelectionRange range) noexcept {
    selectionStart_.store(range.start);
    selectionEnd_.store(range.end);
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new GetStemmedAudioProcessor();
}
