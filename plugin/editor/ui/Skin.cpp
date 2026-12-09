#include "Skin.h"

#include <HvdaUiAssets.h>

#include <cmath>

namespace hvda::ui
{
namespace
{
juce::Image decode(const char* data, int size)
{
    return juce::ImageFileFormat::loadFrom(data, static_cast<size_t>(size));
}

/// Nine-slice of a 2x bitmap into `dest` (logical px). `inset` is the unstretched border, logical px.
void nineSlice(juce::Graphics& g, const juce::Image& img, juce::Rectangle<int> dest, int inset, bool centre)
{
    if (!img.isValid() || dest.isEmpty())
        return;
    const int ix = std::min(inset, dest.getWidth() / 2), iy = std::min(inset, dest.getHeight() / 2);
    const int sw = img.getWidth(), sh = img.getHeight();
    const int dx[] = {dest.getX(), dest.getX() + ix, dest.getRight() - ix, dest.getRight()};
    const int dy[] = {dest.getY(), dest.getY() + iy, dest.getBottom() - iy, dest.getBottom()};
    const int sx[] = {0, inset * 2, sw - inset * 2, sw};
    const int sy[] = {0, inset * 2, sh - inset * 2, sh};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
        {
            if (!centre && r == 1 && c == 1)
                continue;
            const int w = dx[c + 1] - dx[c], h = dy[r + 1] - dy[r];
            if (w > 0 && h > 0 && g.getClipBounds().intersects(juce::Rectangle<int>(dx[c], dy[r], w, h)))
                g.drawImage(img, dx[c], dy[r], w, h, sx[c], sy[r], sx[c + 1] - sx[c], sy[r + 1] - sy[r]);
        }
}
} // namespace

Skin::Skin()
{
    namespace a = HvdaUiAssets;
    faceplate = decode(a::faceplate_jpg, a::faceplate_jpgSize);
    bezel = decode(a::bezel_png, a::bezel_pngSize);
    buttonUp = decode(a::button_up_png, a::button_up_pngSize);
    buttonOver = decode(a::button_over_png, a::button_over_pngSize);
    buttonDown = decode(a::button_down_png, a::button_down_pngSize);
    well = decode(a::well_png, a::well_pngSize);
    knob = decode(a::knob_png, a::knob_pngSize);
    ledOn = decode(a::led_on_png, a::led_on_pngSize);
    ledOff = decode(a::led_off_png, a::led_off_pngSize);
    screw = decode(a::screw_png, a::screw_pngSize);
}

void Skin::drawSliced(juce::Graphics& g, const juce::Image& img, juce::Rectangle<int> face)
{
    nineSlice(g, img, face.expanded(kMargin), kMargin * 2, true);
}

void Skin::drawBezel(juce::Graphics& g, juce::Rectangle<int> screenArea) const
{
    // canvas 180: the frame is 8 px wide around a hole that starts 18 px in
    nineSlice(g, bezel, screenArea.expanded(18), 32, false);
}

void Skin::drawCentred(juce::Graphics& g, const juce::Image& img, juce::Point<float> centre, float scale)
{
    if (!img.isValid())
        return;
    const float w = static_cast<float>(img.getWidth()) * 0.5f * scale, h = static_cast<float>(img.getHeight()) * 0.5f * scale;
    g.drawImage(img, juce::Rectangle<float>(centre.x - w * 0.5f, centre.y - h * 0.5f, w, h));
}

HvdaLookAndFeel::HvdaLookAndFeel()
{
    setColour(juce::PopupMenu::backgroundColourId, Theme::panelRaised);
    setColour(juce::PopupMenu::textColourId, Theme::text);
    setColour(juce::PopupMenu::highlightedBackgroundColourId, Theme::accent);
    setColour(juce::PopupMenu::highlightedTextColourId, Theme::screen);
    setColour(juce::TooltipWindow::backgroundColourId, Theme::panelRaised);
    setColour(juce::TooltipWindow::textColourId, Theme::text);
    setColour(juce::TooltipWindow::outlineColourId, Theme::gridMajor);
    setColour(juce::Slider::textBoxTextColourId, Theme::readout);
    setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour(juce::Slider::textBoxHighlightColourId, Theme::accent.withAlpha(0.4f));
    setColour(juce::TextEditor::highlightedTextColourId, Theme::text);
    setColour(juce::CaretComponent::caretColourId, Theme::accent);
}

juce::Label* HvdaLookAndFeel::createSliderTextBox(juce::Slider& s)
{
    auto* l = juce::LookAndFeel_V4::createSliderTextBox(s);
    l->setFont(Theme::mono(21.0f));
    l->setJustificationType(juce::Justification::centred);
    return l;
}

void HvdaLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float, float, juce::Slider::SliderStyle,
                                       juce::Slider& s)
{
    const bool on = s.isEnabled();
    const float cy = static_cast<float>(y) + static_cast<float>(h) * 0.5f;
    const float x0 = static_cast<float>(x) + 7.0f, x1 = static_cast<float>(x + w) - 7.0f;
    const float px = juce::jlimit(x0, x1, pos);
    g.setColour(Theme::screen);
    g.fillRoundedRectangle(x0 - 3.0f, cy - 3.0f, x1 - x0 + 6.0f, 6.0f, 3.0f);
    g.setColour(Theme::hairline);
    g.drawRoundedRectangle(x0 - 3.0f, cy - 3.0f, x1 - x0 + 6.0f, 6.0f, 3.0f, 1.0f);
    g.setColour(on ? Theme::accent : Theme::textFaint);
    g.fillRoundedRectangle(x0 - 2.0f, cy - 2.0f, std::max(0.0f, px - x0 + 2.0f), 4.0f, 2.0f);
    const float r = s.isMouseOverOrDragging() && on ? 7.0f : 6.0f;
    g.setColour(on ? Theme::text : Theme::textDim);
    g.fillEllipse(px - r, cy - r, 2.0f * r, 2.0f * r);
    g.setColour(Theme::hairline);
    g.drawEllipse(px - r, cy - r, 2.0f * r, 2.0f * r, 1.0f);
}

void HvdaLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float startAngle, float endAngle,
                                       juce::Slider& s)
{
    // At scale 1 the LED ring has radius 92 and each LED is 16 px: 200 px square.
    const float scale = static_cast<float>(std::min(w, h)) / 196.0f;
    const juce::Point<float> c(static_cast<float>(x) + static_cast<float>(w) * 0.5f, static_cast<float>(y) + static_cast<float>(h) * 0.5f);
    const bool on = s.isEnabled();
    Skin::drawCentred(g, skin_->knob, c, scale);

    // LEDs light from twelve o'clock (no offset) towards the value.
    constexpr int kLeds = 25, kMid = kLeds / 2;
    const int at = juce::roundToInt(pos * static_cast<float>(kLeds - 1));
    for (int i = 0; i < kLeds; ++i)
    {
        const float a = startAngle + (endAngle - startAngle) * static_cast<float>(i) / static_cast<float>(kLeds - 1);
        const juce::Point<float> p(c.x + 91.0f * scale * std::sin(a), c.y - 91.0f * scale * std::cos(a));
        const bool lit = on && i >= std::min(kMid, at) && i <= std::max(kMid, at);
        Skin::drawCentred(g, lit ? skin_->ledOn : skin_->ledOff, p, scale);
    }

    const float a = startAngle + (endAngle - startAngle) * pos;
    juce::Path pointer;
    pointer.startNewSubPath(c.x + 22.0f * scale * std::sin(a), c.y - 22.0f * scale * std::cos(a));
    pointer.lineTo(c.x + 48.0f * scale * std::sin(a), c.y - 48.0f * scale * std::cos(a));
    g.setColour(on ? Theme::accent : Theme::textFaint);
    g.strokePath(pointer, juce::PathStrokeType(5.0f * scale, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
}
} // namespace hvda::ui
