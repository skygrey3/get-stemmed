#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace stem_editor::theme {

inline const juce::Colour background{0xff14161a};
inline const juce::Colour panel{0xff1b1f26};
inline const juce::Colour panelAlt{0xff191d23};
inline const juce::Colour outline{0xff2a3038};
inline const juce::Colour gutter{0xff171a20};
inline const juce::Colour text{0xffdfe4ea};
inline const juce::Colour dimText{0xff8b95a3};
inline const juce::Colour accent{0xff4ea8d8};
inline const juce::Colour accentDim{0xff2f6f8f};
inline const juce::Colour playhead{0xfff2f4f7};
inline const juce::Colour selection{0xff4ea8d8};
inline const juce::Colour padZone{0xffd8a24e};
// The loaded clip is neutral, so the accent stays free for the selection and the controls.
inline const juce::Colour mixWave{0xffa7b3c2};
inline const juce::Colour gridLine{0xff262c34};
inline const juce::Colour ok{0xff6cc79a};
inline const juce::Colour warn{0xffe0a84e};
inline const juce::Colour error{0xffe06c6c};

// One hue per stem slot. The model decides how many are actually used.
inline const juce::Colour stemColours[4] = {
    juce::Colour{0xff7f9fe0},
    juce::Colour{0xff58c2b0},
    juce::Colour{0xffe0a15e},
    juce::Colour{0xffd378b4},
};

} // namespace stem_editor::theme

// A quiet, dark audio-tool look: flat panels, one accent, no gradients on chrome.
class StemEditorLookAndFeel final : public juce::LookAndFeel_V4 {
public:
    StemEditorLookAndFeel() {
        juce::LookAndFeel_V4::ColourScheme scheme{
            stem_editor::theme::background, stem_editor::theme::panel,
            stem_editor::theme::panelAlt, stem_editor::theme::outline,
            stem_editor::theme::text, stem_editor::theme::accent,
            stem_editor::theme::accent, stem_editor::theme::accentDim,
            stem_editor::theme::text};
        setColourScheme(scheme);

        setColour(juce::ResizableWindow::backgroundColourId, stem_editor::theme::background);
        setColour(juce::TextButton::buttonColourId, stem_editor::theme::panelAlt);
        setColour(juce::TextButton::buttonOnColourId, stem_editor::theme::accentDim);
        setColour(juce::TextButton::textColourOffId, stem_editor::theme::text);
        setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        setColour(juce::ToggleButton::textColourId, stem_editor::theme::text);
        setColour(juce::ToggleButton::tickColourId, stem_editor::theme::accent);
        setColour(juce::ComboBox::backgroundColourId, stem_editor::theme::panelAlt);
        setColour(juce::ComboBox::outlineColourId, stem_editor::theme::outline);
        setColour(juce::ComboBox::textColourId, stem_editor::theme::text);
        setColour(juce::ComboBox::arrowColourId, stem_editor::theme::dimText);
        setColour(juce::PopupMenu::backgroundColourId, stem_editor::theme::panel);
        setColour(juce::Slider::thumbColourId, stem_editor::theme::accent);
        setColour(juce::Slider::trackColourId, stem_editor::theme::accentDim);
        setColour(juce::Slider::backgroundColourId, stem_editor::theme::outline);
        setColour(juce::Slider::textBoxTextColourId, stem_editor::theme::text);
        setColour(juce::Slider::textBoxBackgroundColourId, stem_editor::theme::panelAlt);
        setColour(juce::Slider::textBoxOutlineColourId, stem_editor::theme::outline);
        setColour(juce::Label::textColourId, stem_editor::theme::text);
        setColour(juce::ProgressBar::backgroundColourId, stem_editor::theme::outline);
        setColour(juce::ProgressBar::foregroundColourId, stem_editor::theme::accent);
        setColour(juce::TooltipWindow::backgroundColourId, stem_editor::theme::panelAlt);
        setColour(juce::TooltipWindow::textColourId, stem_editor::theme::text);
        setColour(juce::TooltipWindow::outlineColourId, stem_editor::theme::outline);
    }

    juce::Font getTextButtonFont(juce::TextButton&, int height) override {
        return juce::Font(juce::FontOptions(std::min(13.0f, static_cast<float>(height) * 0.5f)));
    }
};
