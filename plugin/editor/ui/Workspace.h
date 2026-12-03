#pragma once

#include "TimelineState.h"
#include "TrackModel.h"
#include "WorkspaceBackend.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

namespace hvda::ui
{
class TopBar;
class TrackHeaders;
class Timeline;
class LaneView;
class PianoRoll;
class Inspector;

/// The editor's workspace: a top bar, track headers, a time ruler and either Stack lanes (all tracks as
/// colour lanes with waveforms) or the Pitch piano roll (one track's note blobs, siblings ghosted). Both
/// modes read one shared TimelineState, so switching mode never moves the view.
///
/// Data arrives from a WorkspaceBackend. Analysis finishes on worker threads and only bumps the
/// backend's generation counter; this component notices on a message-thread timer (or refresh()) and
/// derives waveforms / notes / curves on its own worker thread, delivering them to the message thread.
/// Nothing here blocks the message thread on analysis or rendering.
class Workspace : public juce::Component, private juce::Timer
{
public:
    enum class Mode
    {
        Stack,
        Pitch
    };
    struct Prefs
    {
        bool ghostSiblings = true;
        bool showPitchCurves = true;
    };

    // Layout constants (pixels, at 1x).
    static constexpr int kTopBarH = 44;
    static constexpr int kRulerH = 28;
    static constexpr int kHeaderW = 200;
    static constexpr int kInspectorW = 232;
    static constexpr int kGutter = 56; ///< left of the time area: lane labels / pitch scale
    static constexpr int kPitchRowH = 44;

    Workspace();
    ~Workspace() override;

    /// Attaches the data source (null detaches). Not owned; it must outlive the attachment.
    void setBackend(WorkspaceBackend* backend);

    void setMode(Mode m);
    Mode mode() const noexcept { return mode_; }
    /// Selects `id` as the track the piano roll shows (and the target of undo / redo).
    void focusTrack(const TrackId& id);
    const TrackId& focusedTrack() const noexcept { return focused_; }

    // ---- shared timeline ----
    const TimelineState& timeline() const noexcept { return timeline_; }
    void setTimeline(const TimelineState& t);
    void setCursor(int64_t timelineSample);
    /// Zooms by `factor` (> 1 zooms in) keeping the cursor at the same pixel (the view centre when the
    /// cursor is off-screen).
    void zoom(double factor);
    void scrollByFraction(double fractionOfView);
    void fitToTracks();
    /// Sample <-> pixel map of the time area, in the local coordinates of the ruler / lanes / roll.
    TimeAxis timeMap() const;

    // ---- data ----
    /// Pulls the backend's tracks now (message thread).
    void refresh();
    /// What the timer does: refreshes when the backend's generation moved or derived data is pending.
    bool refreshIfChanged();
    /// Number of derived-data jobs (waveform / note views, output envelopes) not yet delivered.
    int pendingJobs() const noexcept { return pendingJobs_.load(); }
    const std::vector<std::shared_ptr<TrackModel>>& tracks() const noexcept { return tracks_; }
    TrackModel* find(const TrackId& id) const;
    WorkspaceBackend* backend() const noexcept { return backend_; }
    const juce::String& statusText() const noexcept { return status_; }

    // ---- interaction (also used by the child components) ----
    void selectTrack(const TrackId& id);
    const TrackId& selectedTrack() const noexcept { return selected_; }
    void setExpanded(const TrackId& id, bool on);
    const std::optional<SampleRange>& selectedNote() const noexcept { return selectedNote_; }
    void selectNote(const std::optional<SampleRange>& r);
    /// Applies a pitch edit to a note of the focused track (one undo step).
    bool setNotePitchOffset(const TrackId& id, const SampleRange& note, float cents);
    bool undoSelected();
    bool redoSelected();
    void wheel(const juce::MouseEvent& e, const juce::MouseWheelDetails& w, bool pitchView);
    const Prefs& prefs() const noexcept { return prefs_; }
    void setPrefs(const Prefs& p);
    float rowScroll() const noexcept { return scrollY_; }
    void scrollRows(float dy);

    /// Row geometry for the current mode, relative to the top of the lane area (before scrolling).
    struct Row
    {
        int y = 0, h = 0;
    };
    std::vector<Row> rowLayout() const;
    int laneAreaHeight() const;
    int contentWidth() const;
    juce::Rectangle<int> laneArea() const; ///< lane / roll area in Workspace coordinates

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override;
    void mouseMagnify(const juce::MouseEvent& e, float scaleFactor) override;

    /// Called by the child components after state they show changed.
    void notifyViewChanged();

private:
    friend class TopBar;
    void timerCallback() override;
    void layoutAll();
    void syncChildren();
    void startDerivedJobs();
    void updateStatus();
    int64_t extentStart() const;
    int64_t extentEnd() const;
    int rowsTotalHeight() const;
    void clampScroll();

    WorkspaceBackend* backend_ = nullptr;
    Mode mode_ = Mode::Stack;
    TimelineState timeline_;
    bool userSetView_ = false;
    TrackId focused_, selected_;
    std::optional<SampleRange> selectedNote_;
    Prefs prefs_;
    float scrollY_ = 0.0f;
    int colourCounter_ = 0;
    uint64_t lastGeneration_ = 0;
    juce::String status_;

    std::vector<std::shared_ptr<TrackModel>> tracks_;
    std::atomic<int> pendingJobs_{0};
    uint64_t epoch_ = 0; ///< bumped by setBackend; async completions of an older epoch are dropped
    std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);

    std::unique_ptr<TopBar> topBar_;
    std::unique_ptr<TrackHeaders> headers_;
    std::unique_ptr<Timeline> ruler_;
    std::vector<std::unique_ptr<LaneView>> lanes_;
    std::unique_ptr<PianoRoll> roll_;
    std::unique_ptr<Inspector> inspector_;
    juce::ThreadPool pool_{juce::ThreadPool::Options{}.withNumberOfThreads(1).withThreadName("HVDA UI derive")};

    JUCE_DECLARE_WEAK_REFERENCEABLE(Workspace)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Workspace)
};
} // namespace hvda::ui
