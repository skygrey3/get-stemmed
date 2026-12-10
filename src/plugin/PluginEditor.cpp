#include "PluginEditor.h"

#include "PluginProcessor.h"

#include <inference/ModelCatalog.h>
#include <inference/StemExporter.h>

#include <filesystem>
#include <string>
#include <vector>

using namespace get_stemmed;

namespace {

constexpr int kToolbarHeight = 40;
constexpr int kStatusHeight = 22;
constexpr int kGutterWidth = 196;
constexpr int kLaneNameRow = 20;
constexpr int kStripButtonRow = 20;
constexpr int kStripButtonWidth = 22;
constexpr int kStripExportWidth = 30;
constexpr int kStripDragWidth = 52;
constexpr int kStripGainTextBox = 40;
constexpr int kMinEditorWidth = 1020;
constexpr int kMinEditorHeight = 500;
constexpr int kMaxEditorWidth = 2400;
constexpr int kMaxEditorHeight = 1500;
constexpr int kDefaultEditorWidth = 1140;
constexpr int kDefaultEditorHeight = 660;
constexpr int kCornerSize = 18;

// One line, so it reads the same in the tooltip and in the status bar.
constexpr const char* kHelpText =
    "Space: play/stop. Mouse wheel: zoom. Shift+drag: pan. Double-click: fit.";

bool isSupportedExtension(const juce::String& extension) {
    const auto ext = extension.toLowerCase();
    return ext == ".wav" || ext == ".flac" || ext == ".aiff" || ext == ".aif" || ext == ".mp3";
}

bool stateBusy(StemEngine::State state) {
    return state == StemEngine::State::Loading || state == StemEngine::State::WarmingUp ||
           state == StemEngine::State::Separating || state == StemEngine::State::Exporting;
}

// The engine names a device, such as Vulkan0. The toolbar badge names the kind of backend.
juce::String backendTag(const std::string& active) {
    if (active.empty()) {
        return {};
    }

    const auto lower = juce::String(active).toLowerCase();
    if (lower.contains("vulkan")) {
        return "Vulkan";
    }
    if (lower.contains("cuda")) {
        return "CUDA";
    }
    if (lower.contains("metal")) {
        return "Metal";
    }
    if (lower.contains("cpu")) {
        return "CPU";
    }
    return juce::String(active);
}

} // namespace

GetStemmedAudioProcessorEditor::GetStemmedAudioProcessorEditor(GetStemmedAudioProcessor& processor)
    : juce::AudioProcessorEditor(&processor), processor_(processor) {
    setLookAndFeel(&lookAndFeel_);
    setWantsKeyboardFocus(true);

    // A host draws the plugin frame and resizes the view from its own border. That border fights a
    // second resizer at the minimum width. The plugin build owns the corner grip instead, and it
    // reports that the view cannot resize, so the host turns its own border off. The standalone
    // build has no host frame, so it keeps the JUCE corner with the editor limits.
    const bool standalone = processor.wrapperType == juce::AudioProcessor::wrapperType_Standalone;

    if (standalone) {
        setResizable(true, true);
        setResizeLimits(kMinEditorWidth, kMinEditorHeight, kMaxEditorWidth, kMaxEditorHeight);
    } else {
        // setResizeLimits() makes the host own the resize again, so the limits live in this
        // constrainer instead.
        setResizable(false, false);
        pluginConstrainer_.setSizeLimits(kMinEditorWidth, kMinEditorHeight, kMaxEditorWidth,
                                         kMaxEditorHeight);
        pluginCorner_ = std::make_unique<juce::ResizableCornerComponent>(this, &pluginConstrainer_);
        pluginCorner_->setAlwaysOnTop(true);
        addAndMakeVisible(*pluginCorner_);
    }

    setSize(kDefaultEditorWidth, kDefaultEditorHeight);

    addAndMakeVisible(loadButton_);
    loadButton_.onClick = [this] { onLoadClicked(); };

    int itemId = 1;
    for (const auto& entry : modelCatalog()) {
        modelBox_.addItem(juce::String(entry.id), itemId);
        if (juce::String(entry.id) == processor_.currentModelId()) {
            modelBox_.setSelectedId(itemId, juce::dontSendNotification);
        }
        ++itemId;
    }
    if (modelBox_.getSelectedId() == 0 && modelBox_.getNumItems() > 0) {
        modelBox_.setSelectedId(1, juce::dontSendNotification);
        processor_.setCurrentModelId(modelBox_.getText());
    }
    modelBox_.onChange = [this] {
        if (modelBox_.getText().isNotEmpty()) {
            processor_.setCurrentModelId(modelBox_.getText());
            repaint();
        }
    };
    addAndMakeVisible(modelBox_);

    modelBox_.setTooltip("Separation model.");

    addAndMakeVisible(separateButton_);
    separateButton_.setColour(juce::TextButton::buttonColourId, theme::accentDim);
    separateButton_.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    separateButton_.setTooltip("Separate the selected region, or cancel the current job.");
    separateButton_.onClick = [this] { onSeparateClicked(); };

    addAndMakeVisible(playButton_);
    playButton_.setColour(juce::TextButton::buttonOnColourId, theme::accentDim);
    playButton_.setTooltip("Play or stop the selection.");
    playButton_.onClick = [this] { onPlayStopClicked(); };

    addAndMakeVisible(stopButton_);
    stopButton_.setTooltip("Stop playback.");
    stopButton_.onClick = [this] {
        processor_.stopPlayback();
        waveform_.setPlayheadSamples(processor_.transport().playheadSourceSamples());
    };

    loopButton_.setClickingTogglesState(true);
    loopButton_.setTooltip("Repeat the selection.");
    loopButton_.onClick = [this] { onLoopClicked(); };
    addAndMakeVisible(loopButton_);

    dragSelectedHandle_.setText("Drag Selected (0)");
    dragSelectedHandle_.setTextSize(12.0f);
    dragSelectedHandle_.setTooltip(
        "Drag the checked stems onto a DAW track list. Each checked stem becomes its own file.");
    dragSelectedHandle_.onDragStart = [this] { startDrag(-1); };
    dragSelectedHandle_.onClick = [this] {
        showHint("Drag onto your DAW tracklist to drop selected stems.");
    };
    addAndMakeVisible(dragSelectedHandle_);

    helpBadge_.onClick = [this] { showHint(kHelpText); };
    addAndMakeVisible(helpBadge_);

    addAndMakeVisible(saveSelectedButton_);
    saveSelectedButton_.setTooltip("Save the checked stems to a folder.");
    saveSelectedButton_.onClick = [this] { onSaveSelectedClicked(); };

    // Export format: the choice parameter is the model, so it saves with the session and re-exports
    // on change without touching inference.
    for (int i = 0; i < GetStemmedAudioProcessor::kExportFormatChoices; ++i) {
        formatBox_.addItem(GetStemmedAudioProcessor::exportFormatName(i), i + 1);
    }
    formatBox_.setSelectedId(processor_.exportFormatChoice() + 1, juce::dontSendNotification);
    formatBox_.setTooltip("Export format");
    formatBox_.onChange = [this] {
        processor_.setExportFormatChoice(formatBox_.getSelectedId() - 1);
    };
    addAndMakeVisible(formatBox_);

    statusLabel_.setText("Load an audio file.", juce::dontSendNotification);
    statusLabel_.setColour(juce::Label::textColourId, theme::dimText);
    statusLabel_.setFont(juce::FontOptions(12.0f));
    addAndMakeVisible(statusLabel_);

    backendLabel_.setJustificationType(juce::Justification::centredRight);
    backendLabel_.setColour(juce::Label::textColourId, theme::accent);
    backendLabel_.setFont(juce::FontOptions(11.0f, juce::Font::bold));
    addAndMakeVisible(backendLabel_);

    progressBar_.setPercentageDisplay(false);
    addAndMakeVisible(progressBar_);

    waveform_.setGutterWidth(kGutterWidth);
    waveform_.onSelectionChanged = [this](std::int64_t start, std::int64_t end) {
        processor_.setSelection(SelectionRange{start, end});
        processor_.setLoop(loopButton_.getToggleState(), SelectionRange{start, end});
        waveform_.setLoopEnabled(loopButton_.getToggleState());
    };
    waveform_.onSeek = [this](std::int64_t sample) { processor_.transport().seekTo(sample); };
    addAndMakeVisible(waveform_);

    installStrips();
    updateFromEngine();
    startTimerHz(30);
}

GetStemmedAudioProcessorEditor::~GetStemmedAudioProcessorEditor() {
    stopTimer();
    chooser_.reset();
    setLookAndFeel(nullptr);
}

void GetStemmedAudioProcessorEditor::installStrips() {
    for (std::size_t index = 0; index < strips_.size(); ++index) {
        auto& strip = strips_[index];
        const auto number = static_cast<int>(index) + 1;
        const auto prefix = "stem" + juce::String(number) + "_";

        // The name is painted in the lane gutter. There is no second label here.
        strip.gain.setSliderStyle(juce::Slider::LinearHorizontal);
        strip.gain.setTextBoxStyle(juce::Slider::TextBoxRight, false, kStripGainTextBox, 16);
        strip.gain.setRange(0.0, 2.0, 0.001);
        strip.gain.setValue(1.0, juce::dontSendNotification);
        strip.gain.setTooltip("Stem gain.");
        addAndMakeVisible(strip.gain);

        strip.mute.setButtonText("M");
        strip.mute.setClickingTogglesState(true);
        strip.mute.setColour(juce::TextButton::buttonOnColourId, theme::warn);
        strip.mute.setTooltip("Mute this stem.");
        strip.mute.setConnectedEdges(juce::Button::ConnectedOnRight);
        strip.solo.setButtonText("S");
        strip.solo.setClickingTogglesState(true);
        strip.solo.setColour(juce::TextButton::buttonOnColourId, theme::ok);
        strip.solo.setTooltip("Solo this stem.");
        strip.solo.setConnectedEdges(juce::Button::ConnectedOnLeft |
                                     juce::Button::ConnectedOnRight);

        strip.exportToggle.setButtonText("EXP");
        strip.exportToggle.setClickingTogglesState(true);
        strip.exportToggle.setColour(juce::TextButton::buttonOnColourId, theme::accentDim);
        strip.exportToggle.setConnectedEdges(juce::Button::ConnectedOnLeft);
        strip.exportToggle.setTooltip(
            "Include this stem in Drag Selected and Save Selected exports.");
        strip.exportToggle.setToggleState(
            ((processor_.stemExportMask() >> index) & 1u) != 0u, juce::dontSendNotification);
        strip.exportToggle.onClick = [this] { refreshExportMask(); };

        addAndMakeVisible(strip.mute);
        addAndMakeVisible(strip.solo);
        addAndMakeVisible(strip.exportToggle);

        strip.drag = std::make_unique<StemDragHandle>();
        strip.drag->setAccent(theme::stemColours[index % 4]);
        strip.drag->setTooltip("Drag this stem onto a DAW track list.");
        strip.drag->onDragStart = [this, index] { startDrag(static_cast<int>(index)); };
        addAndMakeVisible(*strip.drag);

        strip.gainAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            processor_.parameters(), prefix + "gain", strip.gain);
        strip.muteAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
            processor_.parameters(), prefix + "mute", strip.mute);
        strip.soloAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
            processor_.parameters(), prefix + "solo", strip.solo);
    }
}

void GetStemmedAudioProcessorEditor::paint(juce::Graphics& graphics) {
    graphics.fillAll(theme::background);

    auto toolbar = getLocalBounds().removeFromTop(kToolbarHeight);
    graphics.setColour(theme::panel);
    graphics.fillRect(toolbar);
    graphics.setColour(theme::outline);
    graphics.drawHorizontalLine(kToolbarHeight - 1, 0.0f, static_cast<float>(getWidth()));

    // One divider between the file group and the transport group. The export cluster sits at the
    // right edge, so no divider separates it from the transport.
    if (dividerX_ > 0.0f) {
        graphics.setColour(theme::outline.brighter(0.3f));
        graphics.fillRect(dividerX_, static_cast<float>(toolbar.getY()) + 9.0f, 1.0f,
                          static_cast<float>(kToolbarHeight) - 18.0f);
    }

    auto status = getLocalBounds().removeFromBottom(kStatusHeight);
    graphics.setColour(theme::panel);
    graphics.fillRect(status);
    graphics.setColour(theme::outline);
    graphics.drawHorizontalLine(status.getY(), 0.0f, static_cast<float>(getWidth()));
}

void GetStemmedAudioProcessorEditor::resized() {
    auto area = getLocalBounds();
    auto status = area.removeFromBottom(kStatusHeight);
    auto toolbar = area.removeFromTop(kToolbarHeight);

    waveform_.setBounds(area);

    // A host can deliver a narrower rect for one frame. Take widths that never go negative, so a
    // brief small rect lays out cleanly and never asks the host for a size of its own.
    const auto takeLeft = [](juce::Rectangle<int>& rect, int width) {
        return rect.removeFromLeft(std::min(width, std::max(0, rect.getWidth())));
    };
    const auto takeRight = [](juce::Rectangle<int>& rect, int width) {
        return rect.removeFromRight(std::min(width, std::max(0, rect.getWidth())));
    };

    auto row = toolbar.reduced(8, 7);

    // Left: the file group and the transport group.
    loadButton_.setBounds(takeLeft(row, 58));
    takeLeft(row, 6);
    modelBox_.setBounds(takeLeft(row, 150));
    takeLeft(row, 6);
    separateButton_.setBounds(takeLeft(row, 84));

    dividerX_ = static_cast<float>(takeLeft(row, 12).getCentreX());

    playButton_.setBounds(takeLeft(row, 40));
    takeLeft(row, 4);
    stopButton_.setBounds(takeLeft(row, 40));
    takeLeft(row, 4);
    loopButton_.setBounds(takeLeft(row, 40));

    // Right: the export cluster, anchored to the right edge. The space in between stays empty.
    auto exports = takeRight(row, 362);
    formatBox_.setBounds(takeLeft(exports, 120));
    takeLeft(exports, 6);
    dragSelectedHandle_.setBounds(takeLeft(exports, 118));
    takeLeft(exports, 6);
    saveSelectedButton_.setBounds(takeLeft(exports, 112));

    // Status bar: the help badge on the left, the backend badge on the right. The badge keeps a
    // 24 px inset, so it never sits under the standalone resize grip.
    auto statusRow = status.reduced(8, 0);
    helpBadge_.setBounds(takeLeft(statusRow, 20).withSizeKeepingCentre(18, 18));
    takeLeft(statusRow, 8);
    backendLabel_.setBounds(takeRight(statusRow, 24 + 64).withTrimmedRight(24));
    takeRight(statusRow, 8);
    progressBar_.setBounds(takeRight(statusRow, 124).withSizeKeepingCentre(120, 12));
    takeRight(statusRow, 8);
    statusLabel_.setBounds(statusRow);

    // The plugin build owns this grip. It stays at the bottom-right corner on every resize, above
    // the strips and the status bar.
    if (pluginCorner_ != nullptr) {
        auto corner = getLocalBounds().removeFromBottom(kCornerSize).removeFromRight(kCornerSize);
        pluginCorner_->setBounds(corner);
        pluginCorner_->toFront(false);
    }

    waveform_.setGutterWidth(kGutterWidth);
    layoutStrips();
}

void GetStemmedAudioProcessorEditor::layoutStrips() {
    // Re-derive the lane geometry first: the strip positions must come from the same rects the view
    // paints into, never from a previous layout.
    waveform_.layoutLanes();

    for (std::size_t index = 0; index < strips_.size(); ++index) {
        auto& strip = strips_[index];
        const auto lane = static_cast<int>(index) + 1;
        const bool visible = lane < waveform_.laneCount();

        strip.gain.setVisible(visible);
        strip.mute.setVisible(visible);
        strip.solo.setVisible(visible);
        strip.exportToggle.setVisible(visible);
        if (strip.drag) {
            strip.drag->setVisible(visible);
        }

        if (!visible) {
            continue;
        }

        auto control = waveform_.laneControlBounds(lane) +
                       juce::Point<int>(waveform_.getX(), waveform_.getY());
        control.removeFromTop(kLaneNameRow); // the view draws the lane name there

        // Row two: the toggles on the left, the drag grip on the right.
        auto toggles = control.removeFromTop(std::min(kStripButtonRow, control.getHeight()));
        strip.mute.setBounds(toggles.removeFromLeft(kStripButtonWidth));
        strip.solo.setBounds(toggles.removeFromLeft(kStripButtonWidth));
        strip.exportToggle.setBounds(toggles.removeFromLeft(kStripExportWidth));
        if (strip.drag) {
            strip.drag->setBounds(toggles.removeFromRight(kStripDragWidth));
        }

        // Row three: a gain slider across the full width, with a readout when the lane is tall.
        control.removeFromTop(2);
        const bool wideReadout = control.getHeight() >= 24;
        strip.gain.setTextBoxStyle(wideReadout ? juce::Slider::TextBoxRight
                                               : juce::Slider::NoTextBox,
                                   false, wideReadout ? kStripGainTextBox : 0, 16);
        strip.gain.setBounds(control.withHeight(std::min(kStripButtonRow + 2,
                                                         control.getHeight())));
    }
}

void GetStemmedAudioProcessorEditor::timerCallback() {
    updateFromEngine();
}

void GetStemmedAudioProcessorEditor::mouseDown(const juce::MouseEvent&) {
    grabKeyboardFocus();
}

bool GetStemmedAudioProcessorEditor::keyPressed(const juce::KeyPress& key) {
    if (key == juce::KeyPress::spaceKey) {
        togglePlay();
        return true;
    }
    return false;
}

void GetStemmedAudioProcessorEditor::togglePlay() {
    auto& transport = processor_.transport();
    if (transport.isPlaying()) {
        processor_.stopPlayback();
    } else {
        auto selection = processor_.selection();
        if (selection.end <= selection.start) {
            selection = SelectionRange{0, processor_.engine().sourceLength()};
            processor_.setSelection(selection);
            waveform_.setSelection(selection.start, selection.end);
        }
        processor_.playSelection(loopButton_.getToggleState());
    }
}

void GetStemmedAudioProcessorEditor::onLoadClicked() {
    chooser_ = std::make_unique<juce::FileChooser>("Load an audio file", juce::File(),
                                                   "*.wav;*.flac;*.aif;*.aiff;*.mp3");
    chooser_->launchAsync(juce::FileBrowserComponent::openMode |
                              juce::FileBrowserComponent::canSelectFiles,
                          [this](const juce::FileChooser& chooser) {
                              const auto file = chooser.getResult();
                              if (file.existsAsFile()) {
                                  processor_.loadFileAsync(file);
                              }
                          });
}

void GetStemmedAudioProcessorEditor::onSeparateClicked() {
    auto& engine = processor_.engine();

    if (stateBusy(engine.state())) {
        engine.requestCancel();
        return;
    }

    if (modelBox_.getText().isNotEmpty()) {
        processor_.setCurrentModelId(modelBox_.getText());
    }

    auto selection = processor_.selection();
    if (selection.end <= selection.start) {
        selection = SelectionRange{0, engine.sourceLength()};
        processor_.setSelection(selection);
        waveform_.setSelection(selection.start, selection.end);
    }

    processor_.separateSelection(selection);
}

void GetStemmedAudioProcessorEditor::onPlayStopClicked() {
    togglePlay();
}

void GetStemmedAudioProcessorEditor::onLoopClicked() {
    auto selection = processor_.selection();
    if (selection.end <= selection.start) {
        selection = SelectionRange{0, processor_.engine().sourceLength()};
        processor_.setSelection(selection);
        waveform_.setSelection(selection.start, selection.end);
    }
    processor_.setLoop(loopButton_.getToggleState(), selection);
    waveform_.setLoopEnabled(loopButton_.getToggleState());
}

void GetStemmedAudioProcessorEditor::startDrag(int stemIndex) {
    const auto exports = processor_.engine().stemExports();

    juce::StringArray files;
    const auto add = [&files](const std::filesystem::path& path) {
        std::error_code ec;
        if (!path.empty() && std::filesystem::exists(path, ec)) {
            files.add(juce::String(path.wstring().c_str()));
        }
    };

    if (stemIndex < 0) {
        // "Drag Selected": only the checked stems, each as its own file - never a mixdown.
        const auto mask = processor_.stemExportMask();
        for (std::size_t i = 0; i < exports.size(); ++i) {
            if (((mask >> i) & 1u) != 0u) {
                add(exports[i]);
            }
        }
    } else if (static_cast<std::size_t>(stemIndex) < exports.size()) {
        add(exports[static_cast<std::size_t>(stemIndex)]);
    }

    if (files.isEmpty()) {
        statusLabel_.setText("Separate a selection first - there is nothing to drag yet",
                             juce::dontSendNotification);
        statusLabel_.setColour(juce::Label::textColourId, theme::warn);
        return;
    }

    // A DAW project keeps the path it was given, so protect the session from the age-based sweep.
    for (const auto& file : files) {
        StemExporter::markSessionKeep(std::filesystem::path(file.toWideCharPointer()));
    }

    // While our own drag runs, this window refuses file drops. Without the guard a release over the
    // editor reloads the stems into the plugin and throws away the open song.
    externalDragInProgress_ = true;
    performExternalDragDropOfFiles(files, /*canMoveFiles=*/false, this);
    externalDragInProgress_ = false;
}

std::vector<juce::File> GetStemmedAudioProcessorEditor::selectedExportFiles() const {
    std::vector<juce::File> files;

    const auto exports = processor_.engine().stemExports();
    const auto mask = processor_.stemExportMask();

    for (std::size_t i = 0; i < exports.size(); ++i) {
        if (((mask >> i) & 1u) == 0u || exports[i].empty()) {
            continue;
        }

        juce::File file(juce::String(exports[i].wstring().c_str()));
        if (file.existsAsFile()) {
            files.push_back(file);
        }
    }

    return files;
}

void GetStemmedAudioProcessorEditor::refreshExportMask() {
    unsigned mask = 0;
    for (std::size_t i = 0; i < strips_.size(); ++i) {
        if (strips_[i].exportToggle.getToggleState()) {
            mask |= (1u << i);
        }
    }

    processor_.setStemExportMask(mask);
    updateFromEngine(); // the count on the toolbar button updates immediately
}

void GetStemmedAudioProcessorEditor::onSaveSelectedClicked() {
    const auto files = selectedExportFiles();
    if (files.empty()) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::MessageBoxIconType::WarningIcon, "Save selected stems",
            "Nothing to save yet. Separate a selection and check at least one stem.");
        return;
    }

    chooser_ = std::make_unique<juce::FileChooser>(
        "Save " + juce::String(static_cast<int>(files.size())) + " stem files to...",
        juce::File::getSpecialLocation(juce::File::userMusicDirectory), juce::String());

    chooser_->launchAsync(juce::FileBrowserComponent::openMode |
                              juce::FileBrowserComponent::canSelectDirectories,
                          [this](const juce::FileChooser& chooser) {
                              const auto directory = chooser.getResult();
                              if (directory == juce::File()) {
                                  return;
                              }

                              juce::String error;
                              const auto saved = processor_.saveSelectedStems(directory, error);

                              if (saved > 0) {
                                  juce::AlertWindow::showMessageBoxAsync(
                                      juce::MessageBoxIconType::InfoIcon, "Save selected stems",
                                      "Wrote " + juce::String(saved) +
                                          (saved == 1 ? " file to " : " files to ") +
                                          directory.getFullPathName());
                              } else {
                                  juce::AlertWindow::showMessageBoxAsync(
                                      juce::MessageBoxIconType::WarningIcon,
                                      "Save selected stems",
                                      error.isNotEmpty() ? error
                                                         : juce::String("Nothing was written."));
                              }
                          });
}

bool GetStemmedAudioProcessorEditor::isInterestedInFileDrag(const juce::StringArray& files) {
    if (externalDragInProgress_) {
        return false;
    }

    for (const auto& file : files) {
        if (!isSupportedExtension(juce::File(file).getFileExtension())) {
            continue;
        }
        if (isSessionFile(file)) {
            continue; // our own stem file, not a new song
        }
        return true;
    }
    return false;
}

void GetStemmedAudioProcessorEditor::fileDragEnter(const juce::StringArray& files, int, int) {
    if (!isInterestedInFileDrag(files)) {
        waveform_.setDropHighlight(false);
        return;
    }
    waveform_.setDropHighlight(true);
}

void GetStemmedAudioProcessorEditor::fileDragExit(const juce::StringArray&) {
    waveform_.setDropHighlight(false);
}

void GetStemmedAudioProcessorEditor::filesDropped(const juce::StringArray& files, int, int) {
    waveform_.setDropHighlight(false);

    if (externalDragInProgress_) {
        return;
    }

    for (const auto& file : files) {
        if (!isSupportedExtension(juce::File(file).getFileExtension())) {
            continue;
        }
        if (isSessionFile(file)) {
            showHint("That file belongs to the current session and was not loaded.");
            continue;
        }
        processor_.loadFileAsync(juce::File(file));
        return;
    }
}

bool GetStemmedAudioProcessorEditor::isSessionFile(const juce::String& path) const {
    const auto session = processor_.engine().exportDirectory();
    if (session.empty()) {
        return false;
    }
    return StemExporter::isInsideSessionDirectory(std::filesystem::path(path.toWideCharPointer()),
                                                  session);
}

void GetStemmedAudioProcessorEditor::showHint(const juce::String& text) {
    hint_ = text;
    hintUntilMs_ = juce::Time::currentTimeMillis() + 3500;
    updateFromEngine();
}

juce::String GetStemmedAudioProcessorEditor::statusText() const {
    const auto& engine = processor_.engine();

    if (hint_.isNotEmpty() && juce::Time::currentTimeMillis() < hintUntilMs_ &&
        engine.state() == StemEngine::State::Idle) {
        return hint_;
    }

    switch (engine.state()) {
    case StemEngine::State::Loading:
        return "Load audio...";
    case StemEngine::State::WarmingUp:
        return "Warm up the GPU...";
    case StemEngine::State::Separating:
        return "Separate " +
               juce::String(static_cast<int>(engine.progress() * 100.0f)) + "%";
    case StemEngine::State::Exporting:
        return "Export " + juce::String(static_cast<int>(engine.progress() * 100.0f)) + "%";
    case StemEngine::State::Error: {
        const auto error = engine.lastError();
        return error.empty() ? juce::String("Error") : "Error: " + juce::String(error);
    }
    case StemEngine::State::Idle:
    default:
        // A quiet bar when nothing needs attention. Hints and job text arrive above.
        return {};
    }
}

juce::Colour GetStemmedAudioProcessorEditor::statusColour() const {
    switch (processor_.engine().state()) {
    case StemEngine::State::Error:
        return theme::error;
    case StemEngine::State::Loading:
    case StemEngine::State::WarmingUp:
    case StemEngine::State::Separating:
        return theme::warn;
    case StemEngine::State::Idle:
    default:
        return processor_.engine().sourceLength() > 0 ? theme::ok : theme::dimText;
    }
}

void GetStemmedAudioProcessorEditor::refreshDocument() {
    auto& engine = processor_.engine();

    auto mix = engine.mixBuffer();
    if (mix != shownMix_) {
        shownMix_ = mix;
        const auto file = processor_.currentFile();
        waveform_.setDocument(mix, engine.mixPeaks(),
                              file.isEmpty() ? juce::String("no file")
                                             : juce::File(file).getFileName());
    }

    auto stems = engine.stemBuffers();
    if (stems != shownStems_) {
        shownStems_ = stems;

        const auto names = engine.stemNames();
        const auto peaks = engine.stemPeaks();
        std::vector<WaveformView::LaneData> lanes;
        lanes.reserve(stems.size());
        for (std::size_t index = 0; index < stems.size(); ++index) {
            lanes.push_back({index < names.size()
                                 ? juce::String(names[index])
                                 : "stem " + juce::String(static_cast<int>(index) + 1),
                             stems[index], index < peaks.size() ? peaks[index] : nullptr});
        }

        waveform_.setStems(std::move(lanes));
        layoutStrips();
    }
}

void GetStemmedAudioProcessorEditor::updateFromEngine() {
    auto& engine = processor_.engine();
    auto& transport = processor_.transport();

    const auto state = engine.state();
    const bool busy = stateBusy(state);
    const bool hasAudio = engine.sourceLength() > 0;

    progressValue_ = busy ? static_cast<double>(engine.progress()) : 0.0;
    progressBar_.setVisible(busy);

    if (engine.revision() != shownRevision_) {
        shownRevision_ = engine.revision();
        refreshDocument();
    }

    // The bottom bar stays quiet unless there is something to report: a job, an error, or a hint.
    const auto status = statusText();
    if (status != shownStatus_) {
        shownStatus_ = status;
        statusLabel_.setText(status, juce::dontSendNotification);
        statusLabel_.setColour(juce::Label::textColourId, statusColour());
        statusLabel_.setTooltip(status);
    }
    statusLabel_.setVisible(!status.isEmpty());

    // The badge names a real backend, and stays quiet until the engine picks one.
    const auto backend = backendTag(engine.activeBackend());
    if (backend != shownBackend_) {
        shownBackend_ = backend;
        backendLabel_.setText(backend, juce::dontSendNotification);
        backendLabel_.setColour(juce::Label::textColourId,
                                backend.isEmpty() ? theme::dimText : theme::accent);
    }

    const auto file = processor_.currentFile();
    if (file != shownFile_) {
        shownFile_ = file;
        repaint();
    }

    separateButton_.setButtonText(busy ? "Cancel" : "Separate");
    separateButton_.setColour(juce::TextButton::buttonColourId,
                              busy ? theme::error.withAlpha(0.55f) : theme::accentDim);
    separateButton_.setEnabled(busy || hasAudio);

    playButton_.setButtonText("Play");
    playButton_.setToggleState(transport.isPlaying(), juce::dontSendNotification);
    playButton_.setEnabled(hasAudio);
    stopButton_.setEnabled(transport.isPlaying());
    loopButton_.setEnabled(hasAudio);

    const auto exportFiles = selectedExportFiles();
    dragSelectedHandle_.setText("Drag Selected (" +
                                juce::String(static_cast<int>(exportFiles.size())) + ")");
    dragSelectedHandle_.setAvailable(!exportFiles.empty() && !busy);
    saveSelectedButton_.setEnabled(!exportFiles.empty() && !busy);

    if (formatBox_.getSelectedId() != processor_.exportFormatChoice() + 1) {
        formatBox_.setSelectedId(processor_.exportFormatChoice() + 1,
                                 juce::dontSendNotification);
    }

    waveform_.setPlayheadSamples(transport.playheadSourceSamples());
    waveform_.setLoopEnabled(processor_.loopEnabled());

    const auto selection = processor_.selection();
    waveform_.setSelection(selection.start, selection.end);

    if (const auto* entry = findModel(processor_.currentModelId().toStdString())) {
        waveform_.setContextPadSeconds(entry->contextPadSeconds);
    }

#if !defined(NDEBUG)
    if (!autoplayDone_ &&
        juce::SystemStats::getEnvironmentVariable("GET_STEMMED_AUTOPLAY", {}) == "1" &&
        ++autoplayTicks_ > 30 && processor_.engine().sourceLength() > 0 &&
        !processor_.transport().isPlaying()) {
        autoplayDone_ = true;
        loopButton_.setToggleState(true, juce::dontSendNotification);
        togglePlay();
    }
#endif
}
