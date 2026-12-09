#pragma once

#include "FlatButton.h"

namespace hvda::ui
{
class Workspace;

/// Time ruler above the lanes / piano roll: tick labels for the shared view, the edit cursor (click or
/// drag to place it) and the zoom buttons.
class Timeline : public juce::Component
{
public:
    explicit Timeline(Workspace& w);
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;

    /// Seconds between major ticks for a view spanning `seconds` over `pixels` (labels >= ~84 px apart).
    static double tickStepSeconds(double seconds, double pixels);
    static juce::String formatTime(double seconds, double stepSeconds);

private:
    void placeCursor(const juce::MouseEvent& e);
    Workspace& ws_;
    FlatButton zoomOut_{"-", FlatButton::Style::Chip}, zoomIn_{"+", FlatButton::Style::Chip};
};
} // namespace hvda::ui
