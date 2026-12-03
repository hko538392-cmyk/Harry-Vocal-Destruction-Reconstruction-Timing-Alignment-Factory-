#include "NoteBlob.h"

#include "Theme.h"

namespace hvda::ui
{
BlobGeometry blobGeometry(const NoteView& note, float editCents, const TimeAxis& time, int64_t timelineOffset, const PitchAxis& axis,
                          float refRms)
{
    BlobGeometry b;
    const float x0 = static_cast<float>(time.sampleToX(note.range.start + timelineOffset));
    const float x1 = static_cast<float>(time.sampleToX(note.range.end + timelineOffset));
    b.centreY = axis.centsToY(note.centreCents + editCents);
    const float h = (refRms > 0.0f ? note.rms / refRms : 0.0f) * kBlobSemitonesAtRef * axis.semitonePx();
    b.bounds = juce::Rectangle<float>(x0, b.centreY - h * 0.5f, x1 - x0, h);
    return b;
}

void paintBlob(juce::Graphics& g, const BlobGeometry& blob, juce::Colour colour, bool ghost, bool selected, bool edited)
{
    // Thin notes stay visible: the drawn body is never below 4 px (the geometry itself stays exact).
    auto r = blob.bounds;
    if (r.getHeight() < 4.0f)
        r = r.withSizeKeepingCentre(r.getWidth(), 4.0f);
    if (r.getWidth() < 1.5f)
        r = r.withWidth(1.5f);
    const float corner = std::min(r.getHeight() * 0.5f, 6.0f);
    if (ghost)
    {
        g.setColour(colour.withAlpha(0.16f));
        g.fillRoundedRectangle(r, corner);
        g.setColour(colour.withAlpha(0.35f));
        g.drawRoundedRectangle(r, corner, 1.0f);
        return;
    }
    g.setColour(colour.withAlpha(0.78f));
    g.fillRoundedRectangle(r, corner);
    if (edited)
    {
        g.setColour(Theme::edited);
        g.drawRoundedRectangle(r, corner, 1.5f);
    }
    else
    {
        g.setColour(colour.brighter(0.35f));
        g.drawRoundedRectangle(r, corner, 1.0f);
    }
    if (selected)
    {
        g.setColour(Theme::accent);
        g.drawRoundedRectangle(r.expanded(2.0f), corner + 2.0f, 1.5f);
    }
}
} // namespace hvda::ui
