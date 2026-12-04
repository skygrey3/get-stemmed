#include "PluginEditor.h"

#include "PluginProcessor.h"

#include <inference/ModelCatalog.h>

#include <cmath>
#include <cstdint>
#include <string>

namespace {

juce::String secondsText(std::int64_t samples, double rate) {
    if (!(rate > 0.0)) {
        return "0.000 s";
    }
    return juce::String(static_cast<double>(samples) / rate, 3) + " s";
}

} // namespace

StemEditorAudioProcessorEditor::StemEditorAudioProcessorEditor(StemEditorAudioProcessor& processor)
    : juce::AudioProcessorEditor(&processor), processor_(processor) {
    setSize(780, 430);
    setResizable(true, true);

    loadButton_.onClick = [this] { onLoadClicked(); };
    separateButton_.onClick = [this] { onSeparateClicked(); };
    playButton_.onClick = [this] { onPlayClicked(); };
    stopButton_.onClick = [this] { onStopClicked(); };
    loopButton_.onClick = [this] { onLoopClicked(); };

    addAndMakeVisible(loadButton_);
    addAndMakeVisible(separateButton_);
    addAndMakeVisible(playButton_);
    addAndMakeVisible(stopButton_);
    addAndMakeVisible(loopButton_);

    int itemId = 1;
    for (const auto& entry : stem_editor::modelCatalog()) {
        const juce::String id(entry.id);
        modelBox_.addItem(id, itemId++);
        if (id == processor_.currentModelId()) {
            modelBox_.setSelectedId(itemId - 1, juce::dontSendNotification);
        }
    }
    if (modelBox_.getSelectedId() == 0 && modelBox_.getNumItems() > 0) {
        modelBox_.setSelectedId(1, juce::dontSendNotification);
        processor_.setCurrentModelId(modelBox_.getText());
    }
    modelBox_.onChange = [this] {
        if (modelBox_.getText().isNotEmpty()) {
            processor_.setCurrentModelId(modelBox_.getText());
        }
    };
    addAndMakeVisible(modelBox_);

    fileLabel_.setText("No file loaded", juce::dontSendNotification);
    statusLabel_.setText("Idle", juce::dontSendNotification);
    selectionLabel_.setText("Selection 0.000 s - 0.000 s", juce::dontSendNotification);
    addAndMakeVisible(fileLabel_);
    addAndMakeVisible(statusLabel_);
    addAndMakeVisible(selectionLabel_);

    for (auto* slider : {&startSlider_, &endSlider_}) {
        slider->setRange(0.0, 3600.0, 0.001);
        slider->onValueChange = [this] { updateSelectionFromSliders(); };
        addAndMakeVisible(*slider);
    }

    progressBar_.setPercentageDisplay(false);
    addAndMakeVisible(progressBar_);

    for (int stem = 0; stem < static_cast<int>(strips_.size()); ++stem) {
        auto& strip = strips_[static_cast<std::size_t>(stem)];
        const auto number = juce::String(stem + 1);
        const auto prefix = "stem" + number + "_";

        strip.name.setText("Stem " + number, juce::dontSendNotification);
        strip.gain.setRange(0.0, 2.0, 0.001);
        strip.gain.setValue(1.0, juce::dontSendNotification);

        addAndMakeVisible(strip.name);
        addAndMakeVisible(strip.gain);
        addAndMakeVisible(strip.mute);
        addAndMakeVisible(strip.solo);

        strip.gainAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            processor_.parameters(), prefix + "gain", strip.gain);
        strip.muteAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
            processor_.parameters(), prefix + "mute", strip.mute);
        strip.soloAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
            processor_.parameters(), prefix + "solo", strip.solo);
    }

    updateStemNames();
    startTimerHz(30);
}

StemEditorAudioProcessorEditor::~StemEditorAudioProcessorEditor() {
    stopTimer();
    chooser_.reset();
}

void StemEditorAudioProcessorEditor::paint(juce::Graphics& graphics) {
    graphics.fillAll(juce::Colours::darkgrey.darker(0.65f));

    auto area = getLocalBounds().reduced(8);
    area.removeFromTop(24); // header row
    area.removeFromTop(26); // model + separate
    area.removeFromTop(30); // transport

    graphics.setColour(juce::Colours::white.withAlpha(0.75f));
    graphics.setFont(juce::FontOptions(13.0f));
    graphics.drawText("Stems", area.removeFromTop(18), juce::Justification::centredLeft);

    graphics.setColour(juce::Colours::white.withAlpha(0.45f));
    graphics.drawText("Milestone 3 diagnostic panel - waveform editor arrives in Milestone 4",
                      getLocalBounds().reduced(8).removeFromBottom(16),
                      juce::Justification::centredRight);
}

void StemEditorAudioProcessorEditor::resized() {
    auto area = getLocalBounds().reduced(8);

    auto header = area.removeFromTop(24);
    loadButton_.setBounds(header.removeFromRight(120));
    header.removeFromRight(6);
    fileLabel_.setBounds(header);

    area.removeFromTop(4);
    auto modelRow = area.removeFromTop(26);
    modelBox_.setBounds(modelRow.removeFromLeft(180));
    modelRow.removeFromLeft(6);
    separateButton_.setBounds(modelRow.removeFromLeft(100));
    modelRow.removeFromLeft(8);
    progressBar_.setBounds(modelRow);

    area.removeFromTop(6);
    auto transportRow = area.removeFromTop(28);
    playButton_.setBounds(transportRow.removeFromLeft(70));
    transportRow.removeFromLeft(4);
    stopButton_.setBounds(transportRow.removeFromLeft(70));
    transportRow.removeFromLeft(4);
    loopButton_.setBounds(transportRow.removeFromLeft(120));
    transportRow.removeFromLeft(8);
    startSlider_.setBounds(transportRow.removeFromLeft(140));
    transportRow.removeFromLeft(4);
    endSlider_.setBounds(transportRow.removeFromLeft(140));

    area.removeFromTop(4);
    selectionLabel_.setBounds(area.removeFromTop(18));

    area.removeFromTop(6);
    for (auto& strip : strips_) {
        auto row = area.removeFromTop(34);
        strip.name.setBounds(row.removeFromLeft(90));
        strip.solo.setBounds(row.removeFromRight(30));
        row.removeFromRight(4);
        strip.mute.setBounds(row.removeFromRight(30));
        row.removeFromRight(6);
        strip.gain.setBounds(row);
    }

    area.removeFromTop(6);
    statusLabel_.setBounds(area.removeFromTop(std::max(18, area.getHeight() - 20)));
}

void StemEditorAudioProcessorEditor::timerCallback() {
    updateFromEngine();
}

void StemEditorAudioProcessorEditor::onLoadClicked() {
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

void StemEditorAudioProcessorEditor::onSeparateClicked() {
    if (modelBox_.getText().isNotEmpty()) {
        processor_.setCurrentModelId(modelBox_.getText());
    }

    auto selection = processor_.selection();
    if (selection.end <= selection.start) {
        selection = stem_editor::SelectionRange{0, processor_.engine().sourceLength()};
    }
    processor_.separateSelection(selection);
}

void StemEditorAudioProcessorEditor::onPlayClicked() {
    processor_.playSelection(loopButton_.getToggleState());
}

void StemEditorAudioProcessorEditor::onStopClicked() {
    processor_.stopPlayback();
}

void StemEditorAudioProcessorEditor::onLoopClicked() {
    auto selection = processor_.selection();
    if (selection.end <= selection.start) {
        selection = stem_editor::SelectionRange{0, processor_.engine().sourceLength()};
        processor_.setSelection(selection);
    }
    processor_.setLoop(loopButton_.getToggleState(), selection);
}

void StemEditorAudioProcessorEditor::updateSelectionFromSliders() {
    if (adjustingSliders_) {
        return;
    }

    const auto rate = processor_.engine().sourceRate();
    if (!(rate > 0.0)) {
        return;
    }

    const auto start = static_cast<std::int64_t>(std::llround(startSlider_.getValue() * rate));
    const auto end = static_cast<std::int64_t>(std::llround(endSlider_.getValue() * rate));
    const auto current = processor_.selection();

    if (end > start && (start != current.start || end != current.end)) {
        processor_.setSelection(stem_editor::SelectionRange{start, end});
        processor_.setLoop(loopButton_.getToggleState(), processor_.selection());
    }
}

void StemEditorAudioProcessorEditor::updateStemNames() {
    const auto names = processor_.engine().stemNames();

    for (std::size_t index = 0; index < strips_.size(); ++index) {
        auto& strip = strips_[index];
        juce::String label = "Stem " + juce::String(static_cast<int>(index) + 1);
        if (index < names.size()) {
            label = juce::String(names[index]);
        }
        if (strip.name.getText() != label) {
            strip.name.setText(label, juce::dontSendNotification);
        }
    }
}

void StemEditorAudioProcessorEditor::updateFromEngine() {
    auto& engine = processor_.engine();
    auto& transport = processor_.transport();

    progressValue_ = static_cast<double>(engine.progress());

    const auto file = processor_.currentFile();
    if (file != shownFile_) {
        shownFile_ = file;
        fileLabel_.setText(file.isEmpty() ? "No file loaded"
                                          : juce::File(file).getFileName(),
                           juce::dontSendNotification);
    }

    juce::String status;
    switch (engine.state()) {
    case stem_editor::StemEngine::State::Loading:
        status = "Decoding audio...";
        break;
    case stem_editor::StemEngine::State::WarmingUp:
        status = "Warming up GPU...";
        break;
    case stem_editor::StemEngine::State::Separating:
        status = "Separating " + juce::String(static_cast<int>(engine.progress() * 100.0f)) + "%";
        break;
    case stem_editor::StemEngine::State::Error:
        status = "Error: " + juce::String(engine.lastError());
        break;
    case stem_editor::StemEngine::State::Idle:
    default:
        if (engine.sourceLength() <= 0) {
            status = "Idle - load an audio file";
        } else {
            const auto stems = engine.stemNames();
            const auto exported = engine.exportedFiles().size();
            status = "Ready - " + juce::String(stems.size()) + " stem(s), " +
                     juce::String(static_cast<int>(exported)) + " temp WAV(s)" +
                     (engine.activeModel().empty() ? juce::String()
                                                   : " [" + juce::String(engine.activeModel()) + "]");
        }
        break;
    }

    if (status != shownStatus_) {
        shownStatus_ = status;
        statusLabel_.setText(status, juce::dontSendNotification);
    }

    const auto length = engine.sourceLength();
    const auto rate = engine.sourceRate();
    const auto duration = rate > 0.0 ? static_cast<double>(length) / rate : 0.0;

    if (duration > 0.0 && std::abs(duration - loadedDurationSeconds_) > 1e-6) {
        loadedDurationSeconds_ = duration;

        adjustingSliders_ = true;
        startSlider_.setRange(0.0, duration, 0.001);
        endSlider_.setRange(0.0, duration, 0.001);

        auto selection = processor_.selection();
        if (selection.end <= selection.start || selection.end > length) {
            selection = stem_editor::SelectionRange{0, length};
            processor_.setSelection(selection);
        }
        startSlider_.setValue(static_cast<double>(selection.start) / rate, juce::dontSendNotification);
        endSlider_.setValue(static_cast<double>(selection.end) / rate, juce::dontSendNotification);
        adjustingSliders_ = false;
    }

    updateSelectionFromSliders();
    updateStemNames();

    const auto selection = processor_.selection();
    selectionLabel_.setText(
        "Selection " + secondsText(selection.start, rate) + " - " +
            secondsText(selection.end, rate) +
            (transport.isPlaying() ? juce::String("   |   playhead ") +
                                         juce::String(transport.playheadSeconds(), 3) + " s"
                                   : juce::String()),
        juce::dontSendNotification);

    playButton_.setButtonText(transport.isPlaying() ? "Playing" : "Play");
}
