#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace get_stemmed::theme {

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

} // namespace get_stemmed::theme

// A quiet, dark audio-tool look: flat panels, one accent, no gradients on chrome.
class GetStemmedLookAndFeel final : public juce::LookAndFeel_V4 {
public:
    GetStemmedLookAndFeel() {
        juce::LookAndFeel_V4::ColourScheme scheme{
            get_stemmed::theme::background, get_stemmed::theme::panel,
            get_stemmed::theme::panelAlt, get_stemmed::theme::outline,
            get_stemmed::theme::text, get_stemmed::theme::accent,
            get_stemmed::theme::accent, get_stemmed::theme::accentDim,
            get_stemmed::theme::text};
        setColourScheme(scheme);

        setColour(juce::ResizableWindow::backgroundColourId, get_stemmed::theme::background);
        setColour(juce::TextButton::buttonColourId, get_stemmed::theme::panelAlt);
        setColour(juce::TextButton::buttonOnColourId, get_stemmed::theme::accentDim);
        setColour(juce::TextButton::textColourOffId, get_stemmed::theme::text);
        setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        setColour(juce::ToggleButton::textColourId, get_stemmed::theme::text);
        setColour(juce::ToggleButton::tickColourId, get_stemmed::theme::accent);
        setColour(juce::ComboBox::backgroundColourId, get_stemmed::theme::panelAlt);
        setColour(juce::ComboBox::outlineColourId, get_stemmed::theme::outline);
        setColour(juce::ComboBox::textColourId, get_stemmed::theme::text);
        setColour(juce::ComboBox::arrowColourId, get_stemmed::theme::dimText);
        setColour(juce::PopupMenu::backgroundColourId, get_stemmed::theme::panel);
        setColour(juce::Slider::thumbColourId, get_stemmed::theme::accent);
        setColour(juce::Slider::trackColourId, get_stemmed::theme::accentDim);
        setColour(juce::Slider::backgroundColourId, get_stemmed::theme::outline);
        setColour(juce::Slider::textBoxTextColourId, get_stemmed::theme::text);
        setColour(juce::Slider::textBoxBackgroundColourId, get_stemmed::theme::panelAlt);
        setColour(juce::Slider::textBoxOutlineColourId, get_stemmed::theme::outline);
        setColour(juce::Label::textColourId, get_stemmed::theme::text);
        setColour(juce::ProgressBar::backgroundColourId, get_stemmed::theme::outline);
        setColour(juce::ProgressBar::foregroundColourId, get_stemmed::theme::accent);
        setColour(juce::TooltipWindow::backgroundColourId, get_stemmed::theme::panelAlt);
        setColour(juce::TooltipWindow::textColourId, get_stemmed::theme::text);
        setColour(juce::TooltipWindow::outlineColourId, get_stemmed::theme::outline);
    }

    juce::Font getTextButtonFont(juce::TextButton&, int height) override {
        return juce::Font(juce::FontOptions(std::min(13.0f, static_cast<float>(height) * 0.5f)));
    }
};
