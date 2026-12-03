#include "Theme.h"

#include <cmath>

namespace hvda::ui::Theme
{
juce::Colour laneColour(int index)
{
    static const juce::Colour palette[] = {
        juce::Colour(0xff4cc9c0), // teal
        juce::Colour(0xffff8a65), // coral
        juce::Colour(0xfff4c95d), // saffron
        juce::Colour(0xffa78bfa), // violet
        juce::Colour(0xff7dd87f), // moss
        juce::Colour(0xff5fb0ff), // sky
        juce::Colour(0xfff178b6), // rose
        juce::Colour(0xffc2d86a), // lime
    };
    const int n = static_cast<int>(sizeof(palette) / sizeof(palette[0]));
    return palette[((index % n) + n) % n];
}

const juce::String& uiTypefaceName()
{
    static const juce::String name = [] {
        const juce::StringArray wanted{"Avenir Next", "Helvetica Neue", "Inter"};
        const auto installed = juce::Font::findAllTypefaceNames();
        for (const auto& w : wanted)
            if (installed.contains(w))
                return w;
        return juce::Font::getDefaultSansSerifFontName();
    }();
    return name;
}

juce::Font font(FontRole role, bool bold)
{
    float h = 13.0f;
    switch (role)
    {
    case FontRole::Body: h = 13.0f; break;
    case FontRole::Small: h = 11.0f; break;
    case FontRole::Label: h = 10.0f; bold = true; break;
    case FontRole::Title: h = 16.0f; bold = true; break;
    case FontRole::Mono:
        return juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 11.0f, juce::Font::plain));
    }
    return juce::Font(juce::FontOptions(uiTypefaceName(), h, bold ? juce::Font::bold : juce::Font::plain));
}

namespace
{
const char* kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
}

juce::String noteName(float cents)
{
    const int midi = static_cast<int>(std::lround(69.0 + static_cast<double>(cents) / 100.0));
    const int pc = ((midi % 12) + 12) % 12;
    const int octave = static_cast<int>(std::floor(midi / 12.0)) - 1;
    return juce::String(kNames[pc]) + juce::String(octave);
}

juce::String noteNameWithCents(float cents)
{
    const int midi = static_cast<int>(std::lround(69.0 + static_cast<double>(cents) / 100.0));
    const int off = static_cast<int>(std::lround(static_cast<double>(cents) - (midi - 69) * 100.0));
    juce::String s = noteName(cents);
    s << " " << (off >= 0 ? "+" : "") << off << "c";
    return s;
}
} // namespace hvda::ui::Theme
