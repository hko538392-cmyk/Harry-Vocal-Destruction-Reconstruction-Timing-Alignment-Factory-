#pragma once

#include <hvda/model/Edit.h>
#include <hvda/plugin/ControllerCore.h>

#include <juce_core/juce_core.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hvda::ui
{
/// The status-line text for a recovery offer ("" when there is none): what happened, in the user's terms.
inline juce::String recoveryNotice(uint32_t reasons, bool hasCopy)
{
    if (hasCopy)
        return "A newer crash-recovery copy of this session is available";
    if ((reasons & plugin::kRecoveryDecodeFailed) != 0)
        return "This project's saved edits could not be read; your current edits are kept";
    if ((reasons & plugin::kRecoveryHashMismatch) != 0)
        return "A source's audio differs from when this project was saved; your edits are kept";
    return {};
}

/// A track is one audio modification (the take the user sees as one lane). Its id is the core's
/// modification id.
using TrackId = std::string;

/// The three sync controls; the Logic plug-in exposes them as host-automatable parameters.
enum class SyncControl
{
    Align,     ///< 0 / 1: align this track to the lead
    Tightness, ///< 0..1
    Feel       ///< 0..1
};

/// What a track's lane header says about auto-lead and alignment.
enum class SyncBadge
{
    None,
    Lead,     ///< this track is the lead
    Aligning, ///< waiting for the lead's audio to settle, or aligning now
    Aligned,  ///< an aligned layer is really playing
    InTime,   ///< already in time with the lead: left alone
    Failed    ///< could not align (the Inspector says why)
};

/// The Inspector's "Lead" page: everything it shows and the state of its controls, in one value.
struct SyncView
{
    bool enabled = true; ///< "Align to lead"
    double tightness = 0.85, feel = 0.35;
    bool isLead = false;
    bool leadIsManual = false; ///< the lead was chosen with Make lead (not elected)
    bool canMakeLead = false;  ///< needs a capture on this track
    bool failed = false;       ///< the line below is an error (amber)
    SyncBadge badge = SyncBadge::None;
    juce::String leadName;     ///< empty: no lead yet
    int otherPeers = 0;
    juce::String line;         ///< the status sentence; shown whole, wrapped, never truncated
};

/// What the workspace needs to know about one track at one moment. Built on the message thread.
struct TrackSnapshot
{
    TrackId id;
    juce::String name;
    double sampleRate = 48000.0;
    int64_t length = 0;         ///< source samples
    int64_t timelineOffset = 0; ///< timeline sample = source sample + offset
    plugin::AnalysisState state = plugin::AnalysisState::WaitingForAccess;
    float progress = 0.0f;
    bool hashMismatch = false;
    std::shared_ptr<const plugin::AnalysedSource> analysis; ///< immutable; null until analysed
    uint64_t editRevision = 0;
    std::vector<NoteEdit> noteEdits;
    bool canUndo = false, canRedo = false;
    bool outputPending = false; ///< a render of this track is queued or running
    bool muted = false, soloed = false;
    SyncBadge syncBadge = SyncBadge::None;
};

/// The editor's window onto the document. ARA-free so the workspace can be tested headless; the plug-in
/// implements it over ControllerCore (EditorView.cpp). Everything except the two documented methods is
/// called on the message thread only.
class WorkspaceBackend
{
public:
    virtual ~WorkspaceBackend() = default;

    /// Any thread, wait-free: moves whenever any track's status, analysis, edits or render changed. The
    /// editor refreshes only when it moved (analysis results arrive on worker threads: they bump this,
    /// the message-thread timer notices).
    virtual uint64_t generation() const noexcept = 0;
    virtual std::vector<TrackSnapshot> tracks() = 0;

    virtual bool applyNoteEdit(const TrackId&, const NoteEdit&) = 0;
    virtual bool undo(const TrackId&) = 0;
    virtual bool redo(const TrackId&) = 0;
    virtual void setMuted(const TrackId&, bool) = 0;
    virtual void setSoloed(const TrackId&, bool) = 0;

    /// Any thread (the workspace reads output waveforms on its worker thread): mono mix of the track's
    /// processed audio for source samples [start, start + n). False when there is none yet.
    virtual bool readOutput(const TrackId&, int64_t start, int n, float* dst) const = 0;

    /// A/B: whether the host-facing renderer can switch, and the current state.
    virtual bool canAudition() const { return false; }
    virtual bool auditionOriginal() const { return false; }
    virtual void setAuditionOriginal(bool) {}

    /// A newer crash-recovery copy of the session is on offer. Accepting puts the copy's edits on the takes it
    /// covers (replacing what is live there) and returns false if it could not; dismissing keeps what is
    /// live. Either one ends the offer. Message thread.
    virtual bool recoveryAvailable() const { return false; }
    /// ... and whether there is a copy to restore (the offer can also be only a notice).
    virtual bool recoveryHasCopy() const { return false; }
    virtual bool acceptRecovery() { return false; }
    virtual void dismissRecovery() {}

    /// Auto-lead and alignment (the Logic plug-in). When unavailable the Inspector shows only the note page.
    virtual bool syncAvailable() const { return false; }
    virtual SyncView syncView() { return {}; }
    /// A control moved. `begin` / `end` bracket a drag so the host records one automation gesture.
    virtual void setSyncValue(SyncControl, double) {}
    virtual void syncGesture(SyncControl, bool /*begin*/) {}
    /// "Make lead": this track becomes the lead of the group (saved with the project). "Use auto": back to the election.
    virtual void makeLead() {}
    virtual void useAutoLead() {}

    /// A short line for the status area ("Analysing Vox 1: 43%", recovery notices ...). Empty is fine.
    virtual juce::String statusLine() { return {}; }
    /// True while that line reports something that went wrong (the status lamp turns amber).
    virtual bool statusIsWarning() { return false; }
};
} // namespace hvda::ui
