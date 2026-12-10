#pragma once

#include "NoteBlob.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <optional>

namespace hvda::ui
{
class Workspace;

/// Pitch view: the focused track's note blobs on a piano roll (thickness = level, the pitch curve runs
/// through each blob), sibling tracks ghosted behind, a pitch scale on the left. Drag a blob up or down
/// to set its pitch offset (one undo step per drag); double-click a blob to reset it.
class PianoRoll : public juce::Component
{
public:
    explicit PianoRoll(Workspace& w);
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override;

    /// Fits the pitch range to the focused track's notes.
    void refit();
    void scrollPitch(float amount);
    PitchAxis axis() const;

    /// Index of the focused-track note under (x, y), or -1. Exposed for tests.
    int noteAt(juce::Point<float> p) const;

private:
    void paintScale(juce::Graphics& g, const PitchAxis& ax) const;
    void paintCurves(juce::Graphics& g, const TrackModel& t, const PitchAxis& ax, const TimeAxis& tm) const;
    Workspace& ws_;
    float low_ = -1200.0f, high_ = 1200.0f;

    // A drag names its note by track and range, not by index: the focused track can change, or be
    // re-analysed, between mouse-down and mouse-up, and an index would then point at another note.
    struct Drag
    {
        int note = -1; ///< >= 0 while a note is being dragged
        TrackId track;
        SampleRange range{};
        float baseOffset = 0.0f, deltaCents = 0.0f;
        bool moved = false;
    } drag_;
    bool isDragged(const TrackModel& t, const NoteView& n) const noexcept
    {
        return drag_.note >= 0 && t.snap.id == drag_.track && n.range == drag_.range;
    }
};
} // namespace hvda::ui
