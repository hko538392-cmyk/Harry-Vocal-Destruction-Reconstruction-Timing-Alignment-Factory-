#pragma once

#include "Theme.h"
#include "TrackModel.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace hvda::ui
{
class Workspace;

/// One Stack lane: the track's colour, waveform and a thin strip of its notes; expanded, the lane splits
/// into Original and Output (the processed audio). Edited note regions are overlaid in both. While the
/// track is still being read / analysed the lane shows its progress.
class LaneView : public juce::Component
{
public:
    LaneView(Workspace& w, size_t index);
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override;

private:
    TrackModel* model() const;
    void paintWave(juce::Graphics& g, const TrackModel& t, const PeakPyramid& p, juce::Rectangle<int> area, juce::Colour c, float gain,
                  const PeakPyramid* over, juce::Colour overColour) const;
    void paintEdits(juce::Graphics& g, const TrackModel& t, juce::Rectangle<int> area) const;
    void placeCursor(const juce::MouseEvent& e);
    Workspace& ws_;
    size_t index_;
};
} // namespace hvda::ui
