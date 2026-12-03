#pragma once

#include "FlatButton.h"
#include "WorkspaceBackend.h"

#include <memory>
#include <vector>

namespace hvda::ui
{
class Workspace;

/// The track header column: colour chip, name, analysis state / progress, Solo and Mute (which switch the
/// track's audio in this instance), and in Stack mode the lane expander (Original / Output).
class TrackHeaders : public juce::Component
{
public:
    explicit TrackHeaders(Workspace& w);
    ~TrackHeaders() override;
    /// Recreates the rows after tracks were added, removed or reordered.
    void rebuild();
    void layoutRows();
    /// Updates button states and progress from the workspace snapshot.
    void refreshState();
    void paint(juce::Graphics& g) override;
    void resized() override { layoutRows(); }

private:
    class Row;
    Workspace& ws_;
    std::vector<std::unique_ptr<Row>> rows_;
};
} // namespace hvda::ui
