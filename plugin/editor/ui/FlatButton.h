#pragma once

#include "Skin.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace hvda::ui
{
/// The workspace's buttons, in one of four dresses:
///   Cap    a machined key (Undo, Redo, A/B, ...): rendered up / hover / down states; "on" is latched down
///          with a coloured light under the lettering. The key face sits kInset inside the component.
///   Tab    a mode tab: lettering with a coral underline when on.
///   Chip   a small letter toggle (Solo, Mute, zoom) on the screen.
///   Split  the lane expander: two stacked bars (Original / Output).
class FlatButton : public juce::Button
{
public:
    enum class Style
    {
        Cap,
        Tab,
        Chip,
        Split
    };
    static constexpr int kInset = 3;

    explicit FlatButton(const juce::String& text, Style style = Style::Cap, juce::Colour onColour = Theme::accent)
        : juce::Button(text), style_(style), onColour_(onColour)
    {
        setClickingTogglesState(false);
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override
    {
        const bool on = getToggleState();
        const bool enabled = isEnabled();
        const bool hover = enabled && highlighted;
        const auto b = getLocalBounds();
        switch (style_)
        {
        case Style::Cap:
        {
            const auto face = b.reduced(kInset);
            const auto& img = (enabled && down) || on ? skin_->buttonDown : hover ? skin_->buttonOver : skin_->buttonUp;
            g.setOpacity(enabled ? 1.0f : 0.6f);
            Skin::drawSliced(g, img, face);
            g.setOpacity(1.0f);
            if (on)
            {
                g.setColour(onColour_);
                g.fillRoundedRectangle(face.toFloat().withTrimmedTop(static_cast<float>(face.getHeight()) - 5.0f).reduced(10.0f, 1.25f), 1.25f);
            }
            g.setColour(!enabled ? Theme::textFaint : on || hover ? Theme::text : Theme::text.withAlpha(0.85f));
            g.setFont(Theme::din(12.0f));
            g.drawText(getButtonText().toUpperCase(), on ? face.translated(0, -1) : face, juce::Justification::centred, false);
            break;
        }
        case Style::Tab:
        {
            g.setColour(on || hover ? Theme::text : Theme::textDim);
            g.setFont(Theme::din(14.0f));
            g.drawText(getButtonText().toUpperCase(), b.withTrimmedBottom(4), juce::Justification::centred, false);
            if (on)
            {
                g.setColour(onColour_);
                g.fillRect(b.toFloat().withTrimmedTop(static_cast<float>(b.getHeight()) - 2.5f).reduced(6.0f, 0.0f));
            }
            break;
        }
        case Style::Chip:
        {
            const auto r = b.toFloat().reduced(1.0f);
            if (on || hover)
            {
                g.setColour(on ? onColour_ : Theme::gridMajor);
                g.fillRoundedRectangle(r, 3.0f);
            }
            g.setColour(on ? Theme::screen : hover ? Theme::text : Theme::textDim.withAlpha(0.75f));
            g.setFont(Theme::din(getButtonText() == "+" || getButtonText() == "-" ? 16.0f : 11.0f));
            g.drawText(getButtonText(), b, juce::Justification::centred, false);
            break;
        }
        case Style::Split:
        {
            if (hover)
            {
                g.setColour(Theme::gridMajor);
                g.fillRoundedRectangle(b.toFloat().reduced(1.0f), 3.0f);
            }
            const auto icon = b.toFloat().withSizeKeepingCentre(11.0f, 9.0f);
            g.setColour(on ? onColour_ : hover ? Theme::text : Theme::textDim.withAlpha(0.6f));
            g.fillRect(icon.withHeight(3.0f));
            g.fillRect(icon.withTrimmedTop(6.0f));
            break;
        }
        }
    }

private:
    Style style_;
    juce::Colour onColour_;
    juce::SharedResourcePointer<Skin> skin_;
};
} // namespace hvda::ui
