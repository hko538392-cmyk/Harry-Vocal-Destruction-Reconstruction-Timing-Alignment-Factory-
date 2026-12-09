#pragma once

#include "Theme.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace hvda::ui
{
/// The bitmaps rendered by assets/render_assets.py (2x), embedded in the binary. Hold one through
/// juce::SharedResourcePointer: decoded once, released when the last editor closes.
struct Skin
{
    Skin();

    juce::Image faceplate, bezel, buttonUp, buttonOver, buttonDown, well, knob, ledOn, ledOff, screw;

    /// Shadow margin around the cap / window of the button and well bitmaps (logical px).
    static constexpr int kMargin = 8;

    /// A button cap (or read-out window) whose face fills `face`; its shadow spills `kMargin` around it.
    static void drawSliced(juce::Graphics& g, const juce::Image& img, juce::Rectangle<int> face);
    /// The machined frame around the screen `screen`, with the shadow it casts onto the glass.
    void drawBezel(juce::Graphics& g, juce::Rectangle<int> screen) const;
    /// A 2x bitmap centred on `centre`, `scale` logical px per rendered logical px.
    static void drawCentred(juce::Graphics& g, const juce::Image& img, juce::Point<float> centre, float scale = 1.0f);
};

/// Draws the rotary pitch knob, its LED ring and value window; menus and tooltips in the same palette.
class HvdaLookAndFeel : public juce::LookAndFeel_V4
{
public:
    HvdaLookAndFeel();

    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float startAngle, float endAngle,
                          juce::Slider& s) override;
    /// A thin recessed groove with a coral fill to the value and a small round cap (Tightness / Feel).
    void drawLinearSlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float minPos, float maxPos, juce::Slider::SliderStyle style,
                          juce::Slider& s) override;
    juce::Label* createSliderTextBox(juce::Slider& s) override;
    juce::Font getPopupMenuFont() override { return Theme::din(13.0f); }

private:
    juce::SharedResourcePointer<Skin> skin_;
};
} // namespace hvda::ui
