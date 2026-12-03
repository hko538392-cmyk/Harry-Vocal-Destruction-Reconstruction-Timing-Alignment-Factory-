#pragma once

#include "FlatButton.h"

namespace hvda::ui
{
class Workspace;

/// Mode tabs (Stack, Pitch), undo / redo, A/B (original vs processed), status and settings. Every
/// control here does something; features that arrive later (preset, Guide/Dub, Align) are not shown.
class TopBar : public juce::Component
{
public:
    explicit TopBar(Workspace& w);
    void paint(juce::Graphics& g) override;
    void resized() override;
    /// Re-reads mode, undo / redo availability, A/B state and status from the workspace.
    void refreshState();

private:
    void showSettings();
    Workspace& ws_;
    FlatButton stack_{"Stack"}, pitch_{"Pitch"};
    FlatButton undo_{"Undo"}, redo_{"Redo"};
    FlatButton abA_{"A  Original", Theme::ok}, abB_{"B  Processed"};
    FlatButton settings_{"Settings"};
    juce::String status_;
    bool showAB_ = false;
};
} // namespace hvda::ui
