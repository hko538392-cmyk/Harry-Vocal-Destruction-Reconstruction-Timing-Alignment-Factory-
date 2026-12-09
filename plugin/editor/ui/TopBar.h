#pragma once

#include "FlatButton.h"

namespace hvda::ui
{
class Workspace;

/// Wordmark, mode tabs (Stack, Edit), undo / redo, A/B (original vs processed) and settings, lettered on
/// the faceplate. Every control here does something; features that arrive later (preset, Guide/Dub,
/// Align) are not shown.
class TopBar : public juce::Component
{
public:
    explicit TopBar(Workspace& w);
    void paint(juce::Graphics& g) override;
    void resized() override;
    /// Re-reads mode, undo / redo availability and A/B state from the workspace.
    void refreshState();

private:
    void showSettings();
    void showRecovery();
    Workspace& ws_;
    FlatButton stack_{"Stack", FlatButton::Style::Tab}, pitch_{"Edit", FlatButton::Style::Tab};
    FlatButton undo_{"Undo"}, redo_{"Redo"};
    FlatButton abA_{"A  Original", FlatButton::Style::Cap, Theme::ok}, abB_{"B  Processed"};
    FlatButton recovery_{"Recovery"}; ///< only while the backend has a crash-recovery copy on offer
    FlatButton settings_{"Settings"};
    bool showAB_ = false, showRecovery_ = false;
};
} // namespace hvda::ui
