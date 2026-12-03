#pragma once

#include "Theme.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace hvda::ui
{
/// Flat, theme-drawn button used across the workspace. `on` state (toggle) fills with the accent.
class FlatButton : public juce::Button
{
public:
    explicit FlatButton(const juce::String& text, juce::Colour onColour = Theme::accent)
        : juce::Button(text), onColour_(onColour)
    {
        setClickingTogglesState(false);
    }

    void setOnColour(juce::Colour c)
    {
        onColour_ = c;
        repaint();
    }
    void setSmall(bool s)
    {
        small_ = s;
        repaint();
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override
    {
        const auto r = getLocalBounds().toFloat().reduced(0.5f);
        const bool on = getToggleState();
        const bool enabled = isEnabled();
        juce::Colour fill = on ? onColour_.withAlpha(0.9f) : Theme::panelRaised;
        if (enabled && (highlighted || down) && !on)
            fill = fill.brighter(down ? 0.25f : 0.12f);
        g.setColour(fill);
        g.fillRoundedRectangle(r, 4.0f);
        g.setColour(on ? onColour_ : Theme::hairline);
        g.drawRoundedRectangle(r, 4.0f, 1.0f);
        juce::Colour t = on ? Theme::bg : Theme::text;
        if (!enabled)
            t = Theme::textFaint;
        g.setColour(t);
        g.setFont(Theme::font(small_ ? Theme::FontRole::Label : Theme::FontRole::Body, on || small_));
        g.drawText(getButtonText(), getLocalBounds(), juce::Justification::centred, false);
    }

private:
    juce::Colour onColour_;
    bool small_ = false;
};
} // namespace hvda::ui
