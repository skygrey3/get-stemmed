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

    juce::StringArray formatItems;
    for (int i = 0; i < kExportFormatChoices; ++i) {
        formatItems.add(exportFormatName(i));
    }
    layout.add(std::make_unique<juce::AudioParameterChoice>("exportFormat", "Export Format",
                                                           formatItems, 0));

    return layout;
}

juce::String StemEditorAudioProcessor::exportFormatName(int choice) {
    const auto clamped =
        std::clamp(choice, 0, kExportFormatChoices - 1);
    return stem_editor::exportFormatLabel(static_cast<stem_editor::ExportFormat>(clamped));
}

int StemEditorAudioProcessor::exportFormatChoice() const {
    if (auto* value = parameters_.getRawParameterValue("exportFormat")) {
        return static_cast<int>(value->load(std::memory_order_relaxed));
    }
    return 0;
}

void StemEditorAudioProcessor::setExportFormatChoice(int choice) {
    parameters_.getParameterAsValue("exportFormat") =
        std::clamp(choice, 0, kExportFormatChoices - 1);
}

void StemEditorAudioProcessor::parameterChanged(const juce::String& parameterID, float newValue) {
    if (parameterID != "exportFormat") {
        return;
    }

    // Audio thread when the host automates it: no locks, no engine calls here.
    pendingExportFormat_.store(static_cast<int>(newValue), std::memory_order_release);
    triggerAsyncUpdate();
}

void StemEditorAudioProcessor::handleAsyncUpdate() {
    const auto format = pendingExportFormat_.exchange(-1, std::memory_order_acq_rel);
    if (format >= 0 && engine_ != nullptr) {
        engine_->setExportFormat(static_cast<stem_editor::ExportFormat>(format));
    }
}

void StemEditorAudioProcessor::setStemExportMask(unsigned mask) {
    if (exportMask_.exchange(mask, std::memory_order_acq_rel) == mask) {
        return;
    }
    if (engine_ != nullptr) {
        engine_->setExportMask(mask);
    }
}

int StemEditorAudioProcessor::saveSelectedStems(const juce::File& destination,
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
    engine_->setExportMask(exportMask_.load(std::memory_order_acquire));
    engine_->setExportFormat(
        static_cast<stem_editor::ExportFormat>(exportFormatChoice()));
    parameters_.addParameterListener("exportFormat", this);
    exportWatchAttached_ = true;

    worker_ = std::make_unique<StemWorkerThread>(*engine_);
    worker_->startThread(juce::Thread::Priority::normal);

#if !defined(NDEBUG)
    // Debug-only teardown probe: with STEM_EDITOR_AUTOLOAD_WAV set, the plugin starts decoding (and
    // warming the model) the moment it is created, so pluginval's create/destroy and editor
    // open/close loops tear down a busy worker. Release builds and normal runs are inert.
    const auto autoload =
        juce::SystemStats::getEnvironmentVariable("STEM_EDITOR_AUTOLOAD_WAV", {});
    if (autoload.isNotEmpty()) {
        loadFileAsync(juce::File(autoload));
    }
#endif
}

StemEditorAudioProcessor::~StemEditorAudioProcessor() {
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

        // MP3 reports an estimated length, so the decoder tolerates a short read instead of
        // demanding exactly lengthInSamples frames (see DecodeAudio.h). The frame limit comes from
        // the free RAM, and a clip that passes it is rejected, never trimmed.
        const auto free = stem_editor::querySystemMemory().availableBytes;
        const auto budget = stem_editor::usableBytes(free, kMemoryHeadroom);
        const auto frameLimit =
            budget > 0 ? budget / static_cast<std::int64_t>(sizeof(float) * 2) : 0;

        return stem_editor::plugin::decodeAudioFile(*reader, out, error, 2, frameLimit, free);
    };

    options.createSeparator = [](std::string_view modelId,
                                 std::string& error) -> std::unique_ptr<stem_editor::IStemSeparator> {
        return stem_editor::openModel(std::string(modelId), stem_editor::StemsDevice::Auto, error);
    };

    options.exportRoot = stem_editor::getTempExportDirectory();
    options.sessionLabel = "StemEditor";
    options.defaultModelId = currentModelId().toStdString();
    options.availableMemoryBytes = [] { return stem_editor::querySystemMemory().availableBytes; };
    options.memoryHeadroomFraction = kMemoryHeadroom;
    options.exportFormat =
        static_cast<stem_editor::ExportFormat>(exportFormatChoice());
    options.exportMask = exportMask_.load(std::memory_order_acquire);

    // FLAC and Ogg go through JUCE (in EncodeAudio.h) so inference/ stays JUCE-free.
    options.encode = [](const std::filesystem::path& path, const stem_editor::AudioView& audio,
                        stem_editor::ExportFormat format, std::string& error) {
        return stem_editor::plugin::encodeAudioFile(path, audio, format, error);
    };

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
    state.setProperty("exportMask", static_cast<int>(stemExportMask()), nullptr);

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
