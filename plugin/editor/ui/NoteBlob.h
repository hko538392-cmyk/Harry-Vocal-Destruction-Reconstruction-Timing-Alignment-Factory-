#pragma once

#include "TimelineState.h"
#include "TrackModel.h"

#include <juce_graphics/juce_graphics.h>

namespace hvda::ui
{
/// Vertical pitch mapping of the piano roll: cents (re A4) <-> pixel y over [y0, y1), high pitch on top.
struct PitchAxis
{
    float lowCents = -1200.0f, highCents = 1200.0f;
    float y0 = 0.0f, y1 = 100.0f;

    float pixelsPerCent() const { return (y1 - y0) / std::max(1.0f, highCents - lowCents); }
    float semitonePx() const { return pixelsPerCent() * 100.0f; }
    float centsToY(float cents) const { return y1 - (cents - lowCents) * pixelsPerCent(); }
    float yToCents(float y) const { return lowCents + (y1 - y) / pixelsPerCent(); }
};

/// Height of a blob that carries the loudest note of its track, in semitones. A quieter note is
/// proportionally thinner: height = rms / refRms * kBlobSemitonesAtRef * semitone pixels.
constexpr float kBlobSemitonesAtRef = 1.0f;

struct BlobGeometry
{
    juce::Rectangle<float> bounds; ///< x spans the note, y is centred on the (edited) pitch, height ~ level
    float centreY = 0.0f;
};

/// Pure geometry of one note blob. `editCents` is the pitch edit applied to the note;
/// `timelineOffset` moves source samples onto the shared timeline.
BlobGeometry blobGeometry(const NoteView& note, float editCents, const TimeAxis& time, int64_t timelineOffset, const PitchAxis& axis,
                          float refRms);

/// Draws one blob (rounded body, level-proportional thickness) in `colour`. `ghost`: a sibling track's
/// note, dim and unfilled-looking; `selected`: outlined in the accent.
void paintBlob(juce::Graphics& g, const BlobGeometry& blob, juce::Colour colour, bool ghost, bool selected, bool edited);
} // namespace hvda::ui
