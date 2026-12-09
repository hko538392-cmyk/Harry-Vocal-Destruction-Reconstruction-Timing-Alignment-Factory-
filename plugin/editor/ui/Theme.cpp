#include "Theme.h"

#include <cmath>

namespace hvda::ui::Theme
{
juce::Colour laneColour(int index)
{
    static const juce::Colour palette[] = {
        juce::Colour(0xffff7a59), // coral
        juce::Colour(0xff6fa8bf), // steel blue
        juce::Colour(0xff9c8fd6), // violet
        juce::Colour(0xff8cbf9b), // sage
        juce::Colour(0xffd9b475), // sand
        juce::Colour(0xffd68aa6), // rose
        juce::Colour(0xff7f9fdc), // periwinkle
        juce::Colour(0xffb4c277), // olive
    };
    const int n = static_cast<int>(sizeof(palette) / sizeof(palette[0]));
    return palette[((index % n) + n) % n];
}

namespace
{
juce::String firstInstalled(const juce::StringArray& wanted, const juce::String& fallback)
{
    static const juce::StringArray installed = juce::Font::findAllTypefaceNames();
    for (const auto& w : wanted)
        if (installed.contains(w))
            return w;
    return fallback;
}

juce::Font make(const juce::String& name, const juce::String& style, float pointHeight)
{
    auto o = juce::FontOptions().withName(name).withPointHeight(pointHeight);
    if (style.isNotEmpty())
        o = o.withStyle(style);
    return juce::Font(o);
}
} // namespace

const juce::String& uiTypefaceName()
{
    static const juce::String name = firstInstalled({"DIN Alternate", "Helvetica Neue"}, juce::Font::getDefaultSansSerifFontName());
    return name;
}

const juce::String& displayTypefaceName()
{
    static const juce::String name = firstInstalled({"DIN Condensed", "Avenir Next Condensed"}, juce::Font::getDefaultSansSerifFontName());
    return name;
}

const juce::String& monoTypefaceName()
{
    static const juce::String name = [] {
        // SF Mono ships inside macOS under a hidden family name that the installed-font list leaves out:
        // ask for it, and take it only if what comes back really is monospaced.
        const juce::String system = ".SF NS Mono";
        const juce::Font probe = make(system, "Regular", 20.0f);
        const bool isMono = std::abs(juce::GlyphArrangement::getStringWidth(probe, "iiii")
                                     - juce::GlyphArrangement::getStringWidth(probe, "WWWW")) < 0.5f;
        return firstInstalled({"SF Mono"}, isMono ? system : firstInstalled({"Menlo"}, juce::Font::getDefaultMonospacedFontName()));
    }();
    return name;
}

juce::Font display(float h)
{
    return make(displayTypefaceName(), "Bold", h);
}

juce::Font din(float h)
{
    return make(uiTypefaceName(), "Bold", h);
}

juce::Font mono(float h)
{
    return make(monoTypefaceName(), "Regular", h);
}

juce::Font font(FontRole role)
{
    switch (role)
    {
    case FontRole::Small: return din(12.0f);
    case FontRole::Label: return din(11.0f);
    case FontRole::Title: return display(24.0f);
    case FontRole::Mono: return mono(11.0f);
    case FontRole::Body: break;
    }
    return din(13.0f);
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
