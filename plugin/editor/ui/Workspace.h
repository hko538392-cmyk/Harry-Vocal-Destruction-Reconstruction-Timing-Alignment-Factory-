#pragma once

#include "Skin.h"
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
class StatusBar;

/// The editor's workspace, laid out on a faceplate: a top bar, a screen set into a metal bezel, a control
/// panel on its right and a status bar below. The screen holds a time ruler, the take lanes and, under
/// them, the pitch editor of the selected take. Stack mode gives the lanes up to half of the screen; Edit
/// (Mode::Pitch) shrinks them to compact rows for a large editor. Both modes read one shared
/// TimelineState, so switching mode never moves the view.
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
    static constexpr int kTopBarH = 66;      ///< window top to screen top
    static constexpr int kRulerH = 22;
    static constexpr int kEditorHeaderH = 32;
    static constexpr int kGutter = 150;      ///< left of the time area: track headers / pitch scale
    static constexpr int kTimePad = 8;       ///< right of the time area
    static constexpr int kCompactRowH = 34;  ///< lane height in Edit mode

    /// Where everything sits for the current size, mode and status text (Workspace coordinates).
    struct Frame
    {
        int margin = 28;
        juce::Rectangle<int> screen, ruler, lanes, editorHeader, editor, panel, status;
    };
    Frame frame() const;

    Workspace();
    ~Workspace() override;

    /// Attaches the data source (null detaches). Not owned; it must outlive the attachment.
    void setBackend(WorkspaceBackend* backend);

    void setMode(Mode m);
    Mode mode() const noexcept { return mode_; }
    /// Selects `id` as the track the pitch editor shows (and the target of undo / redo).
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
    /// Sample <-> pixel map of the time area, in the local coordinates of the ruler / lanes / roll (all
    /// three start at the screen's left edge).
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
    Inspector& inspector() const noexcept { return *inspector_; }
    const juce::String& statusText() const noexcept { return status_; }
    /// A second report shown on the right of the status bar (the Logic plug-in's peer probe).
    void setPeerStatus(const juce::String& text);
    const juce::String& peerStatus() const noexcept { return peers_; }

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
    /// Answers the backend's crash-recovery offer (see WorkspaceBackend).
    bool acceptRecovery();
    /// The recovery button's menu: item 1 restores the copy (disabled when there is none), item 2 keeps the
    /// current session.
    juce::PopupMenu recoveryMenu() const;
    void dismissRecovery();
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
    int contentWidth() const; ///< width of the screen
    juce::Rectangle<int> laneArea() const; ///< lane area in Workspace coordinates

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override;
    void mouseMagnify(const juce::MouseEvent& e, float scaleFactor) override;
    void paintOverChildren(juce::Graphics& g) override;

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
    juce::Rectangle<int> screenBounds() const;
    int laneCap() const;
    void paintChrome(juce::Graphics& g);
    void paintEditorHeader(juce::Graphics& g, juce::Rectangle<int> r) const;
    void updateStatusBar();
    int measureStatusHeight() const;
    void repaintTimeViews();

    juce::SharedResourcePointer<Skin> skin_;
    HvdaLookAndFeel lookAndFeel_;
    juce::Image chrome_; ///< faceplate, screws and bezel, cached for the current layout
    juce::Rectangle<int> chromeScreen_; ///< the screen rectangle the cached bezel frames
    int statusH_ = 56; ///< status bar height (measured when its text or the width changes, not per query)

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
    juce::String status_, peers_;

    std::vector<std::shared_ptr<TrackModel>> tracks_;
    std::atomic<int> pendingJobs_{0};
    uint64_t epoch_ = 0; ///< bumped by setBackend; async completions of an older epoch are dropped
    std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);

    std::unique_ptr<TopBar> topBar_;
    juce::Component laneHolder_; ///< clips the scrolled lanes
    std::unique_ptr<TrackHeaders> headers_;
    std::unique_ptr<Timeline> ruler_;
    std::vector<std::unique_ptr<LaneView>> lanes_;
    std::unique_ptr<PianoRoll> roll_;
    std::unique_ptr<Inspector> inspector_;
    std::unique_ptr<StatusBar> statusBar_;
    juce::TooltipWindow tooltips_{this, 600};
    juce::ThreadPool pool_{juce::ThreadPool::Options{}.withNumberOfThreads(1).withThreadName("HVDA UI derive")};

    JUCE_DECLARE_WEAK_REFERENCEABLE(Workspace)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Workspace)
};
} // namespace hvda::ui
