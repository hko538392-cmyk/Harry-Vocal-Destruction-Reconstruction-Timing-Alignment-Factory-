#pragma once

#include <ui/WorkspaceBackend.h>

#include <hvda/plugin/CaptureEngine.h>
#include <hvda/plugin/MixSession.h>
#include <hvda/plugin/VocalSync.h>

#include <juce_core/juce_core.h>

#include <atomic>
#include <functional>

// HVDA Editor for Logic: the shared Workspace over the capture engine (the non-ARA counterpart of
// AraEditorBackend in plugin/editor/EditorView.cpp). JUCE GUI only (no plug-in wrapper), so
// tests/plugin/workspace_test.cpp drives it headless with a real CaptureEngine.

namespace hvda::ui
{
/// The status line of the capture plug-in: "Play the track once to load it" until the first capture,
/// then per-span progress ("0:00.5-0:42.0 ready  ·  0:51.2-1:10.4 analysing 43%", timeline positions),
/// plus loading, missing-file, outside-the-capture-range, sample-rate, write-failure and dropped-audio
/// notices. No action is ever asked of the user beyond
/// playing the track (No-record rule, amended for this plug-in).
juce::String captureStatusLine(const plugin::CaptureStatus& st, const juce::String& recoveryNotice, uint64_t offlineFailures);
/// "m:ss.s" of a timeline sample position.
juce::String formatTimelinePosition(int64_t samples, double sampleRate);

/// One track: the captured take of the track the plug-in sits on. No lanes before the first capture.
class CaptureBackend : public WorkspaceBackend
{
public:
    static constexpr const char* kUnnamedTrack = "Captured track";

    /// How the plug-in shell learns of sync control changes: it owns the host-automatable parameters, so
    /// the editor's sliders go through it (and the host records them). Both are optional.
    struct SyncHooks
    {
        std::function<void(SyncControl, double)> set;
        std::function<void(SyncControl, bool)> gesture;
    };

    /// `sync` (not owned, outlives the backend) turns on the Inspector's Lead page and the lane badge; null
    /// is a plug-in without auto-lead.
    explicit CaptureBackend(plugin::CaptureEngine& engine, const juce::String& trackName = {}, plugin::VocalSync* sync = nullptr,
                            SyncHooks hooks = {});
    ~CaptureBackend() override;

    /// Message thread: the host's name for the track (empty: the host never told us).
    void setTrackName(const juce::String& name);

    uint64_t generation() const noexcept override
    {
        return engine_.generation() + nameChanges_.load() + (sync_ != nullptr ? sync_->generation() : 0);
    }
    std::vector<TrackSnapshot> tracks() override;

    bool applyNoteEdit(const TrackId&, const NoteEdit&) override;
    bool undo(const TrackId& id) override { return engine_.core().undo(id); }
    bool redo(const TrackId& id) override { return engine_.core().redo(id); }
    void setMuted(const TrackId& id, bool on) override { mix_.setMuted(id, on); }
    void setSoloed(const TrackId& id, bool on) override { mix_.setSoloed(id, on); }
    bool readOutput(const TrackId& id, int64_t start, int n, float* dst) const override
    {
        return engine_.core().readOutputMono(id, start, n, dst);
    }

    bool canAudition() const override { return true; }
    bool auditionOriginal() const override { return engine_.core().auditionOriginal(); }
    void setAuditionOriginal(bool on) override
    {
        engine_.core().setAuditionOriginal(on);
        auditionSetByUs_ = on;
    }

    bool recoveryAvailable() const override { return engine_.core().recoveryAvailable(); }
    bool recoveryHasCopy() const override { return engine_.core().hasRecoveryCandidate(); }
    bool acceptRecovery() override { return engine_.core().acceptRecovery(); }
    void dismissRecovery() override { engine_.core().dismissRecovery(); }

    bool syncAvailable() const override { return sync_ != nullptr; }
    SyncView syncView() override;
    void setSyncValue(SyncControl c, double v) override;
    void syncGesture(SyncControl c, bool begin) override
    {
        if (hooks_.gesture)
            hooks_.gesture(c, begin);
    }
    void makeLead() override
    {
        if (sync_ != nullptr)
            sync_->makeLead();
    }
    void useAutoLead() override
    {
        if (sync_ != nullptr)
            sync_->setAuto();
    }

    juce::String statusLine() override;
    bool statusIsWarning() override;

private:
    plugin::CaptureEngine& engine_;
    juce::String name_;
    std::atomic<uint64_t> nameChanges_{0};
    plugin::VocalSync* sync_ = nullptr;
    SyncHooks hooks_;
    plugin::MixSession mix_;
    bool auditionSetByUs_ = false;
};
} // namespace hvda::ui
