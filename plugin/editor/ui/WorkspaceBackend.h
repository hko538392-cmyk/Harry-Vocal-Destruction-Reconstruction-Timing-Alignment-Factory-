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
/// A track is one audio modification (the take the user sees as one lane). Its id is the core's
/// modification id.
using TrackId = std::string;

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

    /// A short line for the status area ("Analysing Vox 1: 43%", recovery notices ...). Empty is fine.
    virtual juce::String statusLine() { return {}; }
    /// True while that line reports something that went wrong (the status lamp turns amber).
    virtual bool statusIsWarning() { return false; }
};
} // namespace hvda::ui
