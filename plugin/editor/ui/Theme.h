#pragma once

#include <juce_graphics/juce_graphics.h>

namespace hvda::ui
{
/// HVDA's visual identity: a dark studio palette (ink-blue graphite surfaces, warm signal accents) and
/// one place for typography. Everything the UI paints with comes from here.
///
/// Typeface: no OFL font ships in the repository (nothing is downloaded), so the face is a system font
/// chosen behind Theme::font(); bundling a font later means changing uiTypefaceName() only.
namespace Theme
{
// surfaces, darkest to lightest
inline const juce::Colour bg{0xff0d0f13};
inline const juce::Colour panel{0xff14171d};
inline const juce::Colour panelRaised{0xff1b1f27};
inline const juce::Colour lane{0xff10131a};
inline const juce::Colour laneAlt{0xff12161e};
inline const juce::Colour hairline{0xff252a35};
inline const juce::Colour gridMajor{0xff2c3240};
inline const juce::Colour gridMinor{0xff1b2029};
// text
inline const juce::Colour text{0xffe6e9ef};
inline const juce::Colour textDim{0xff8f97a8};
inline const juce::Colour textFaint{0xff5d6577};
// accents
inline const juce::Colour accent{0xffffb547}; ///< amber: selection, cursor, active mode
inline const juce::Colour accentSoft{0x33ffb547};
inline const juce::Colour ok{0xff5ad1a5};
inline const juce::Colour warn{0xffff7a59};
inline const juce::Colour edited{0xffff5c8a}; ///< edited material (output overlay, moved blobs)

/// One colour per track, cycling.
juce::Colour laneColour(int index);

enum class FontRole
{
    Body,
    Small,
    Label, ///< micro labels
    Title,
    Mono ///< numeric readouts
};
juce::Font font(FontRole role = FontRole::Body, bool bold = false);
const juce::String& uiTypefaceName();

/// Pitch helpers shared by the piano roll and the inspector (cents relative to A4 = 440 Hz).
juce::String noteName(float cents);
/// "C#4 +12c"
juce::String noteNameWithCents(float cents);
} // namespace Theme
} // namespace hvda::ui
