#pragma once

#include <juce_graphics/juce_graphics.h>

namespace hvda::ui
{
/// HVDA's visual identity: a blue-black machined faceplate around a recessed screen, ivory lettering,
/// coral for the singer and cyan for pitch. Everything the UI paints with comes from here (the rendered
/// bitmaps are in Skin).
///
/// Typefaces are macOS system fonts asked for by name (DIN Condensed, DIN Alternate, SF Mono), each with
/// a fallback; no font file ships with the plug-in.
namespace Theme
{
// surfaces
inline const juce::Colour bg{0xff171e29};          ///< faceplate, where the bitmap does not reach
inline const juce::Colour screen{0xff0a1016};      ///< the glass inside the bezel
inline const juce::Colour panel{0xff111c27};       ///< editor header and ruler strips
inline const juce::Colour panelRaised{0xff1e2733};
inline const juce::Colour lane{0xff222428};
inline const juce::Colour laneAlt{0xff1e2024};
inline const juce::Colour laneSelected{0xff13212f};
inline const juce::Colour rowLight{0xff1c1e21};    ///< natural-note rows of the pitch editor
inline const juce::Colour rowDark{0xff0e161f};     ///< sharp-note rows
inline const juce::Colour hairline{0xff1c2a38};
inline const juce::Colour gridMajor{0xff2c3d4e};
// text
inline const juce::Colour text{0xfff3e6df};        ///< ivory
inline const juce::Colour textDim{0xff93a3b1};     ///< muted
inline const juce::Colour textFaint{0xff5a6b7a};
inline const juce::Colour readout{0xffffd9cc};     ///< numbers in recessed windows
// accents
inline const juce::Colour accent{0xffff7a59};      ///< coral: active mode, lit LEDs, selection
inline const juce::Colour ok{0xff5ce1e6};          ///< cyan: pitch line, ready
inline const juce::Colour warn{0xffffb347};        ///< amber: failures, mute
inline const juce::Colour edited{0xff5ce1e6};      ///< edited material (processed overlay)
inline const juce::Colour noteBody{0xffc4573f};
inline const juce::Colour noteEdge{0xffff9a7e};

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
juce::Font font(FontRole role = FontRole::Body);
/// DIN Condensed: the wordmark and section titles.
juce::Font display(float pointHeight);
/// DIN Alternate: every other label.
juce::Font din(float pointHeight);
/// SF Mono: numbers.
juce::Font mono(float pointHeight);
const juce::String& uiTypefaceName();
const juce::String& displayTypefaceName();
const juce::String& monoTypefaceName();

/// Pitch helpers shared by the piano roll and the inspector (cents relative to A4 = 440 Hz).
juce::String noteName(float cents);
/// "C#4 +12c"
juce::String noteNameWithCents(float cents);
} // namespace Theme
} // namespace hvda::ui
