#include "CaptureBackend.h"

#include <cmath>

namespace hvda::ui
{
using plugin::CaptureEngine;
using plugin::SpanState;

juce::String formatTimelinePosition(int64_t samples, double sampleRate)
{
    const double s = sampleRate > 0 ? static_cast<double>(samples) / sampleRate : 0.0;
    const int whole = static_cast<int>(std::floor(s));
    const int tenths = static_cast<int>(std::floor((s - whole) * 10.0));
    return juce::String(whole / 60) + ":" + juce::String(whole % 60).paddedLeft('0', 2) + "." + juce::String(tenths);
}

juce::String captureStatusLine(const plugin::CaptureStatus& st, const juce::String& recoveryNotice, uint64_t offlineFailures)
{
    juce::StringArray parts;
    if (st.rateMismatch)
        parts.add("Captured at " + juce::String(st.sampleRate, 0) + " Hz: set the project to that rate to hear the edits");
    if (st.storeFailed)
        parts.add("Cannot write the capture file in " + juce::String(st.captureDir));
    if (st.loading)
        parts.add("Loading the captured audio...");
    if (st.filesMissing)
        parts.add("Captured audio is missing or was changed by another copy of this project (edits kept): play the track to re-capture it");
    if (st.outOfRange)
        parts.add("Playback at " + formatTimelinePosition(st.outOfRangeAt, st.sampleRate) + " is outside the capture range ("
                  + formatTimelinePosition(st.timelineOrigin, st.sampleRate) + "-"
                  + formatTimelinePosition(st.timelineOrigin + st.windowFrames, st.sampleRate) + "): nothing there is captured");
    if (!st.captured && !st.filesMissing && !st.loading && !st.outOfRange)
        parts.add("Play the track once to load it");
    if (st.captured)
    {
        int ready = 0, analysing = 0, changed = 0, waiting = 0;
        juce::StringArray spans;
        for (const auto& s : st.spans)
        {
            juce::String what;
            switch (s.state)
            {
            case SpanState::Ready:
                ++ready;
                what = "ready";
                break;
            case SpanState::Analysing:
                ++analysing;
                what = "analysing";
                if (st.analysis == plugin::AnalysisState::Reading || st.analysis == plugin::AnalysisState::Analysing)
                    what << " " << juce::roundToInt(st.progress * 100.0f) << "%";
                break;
            case SpanState::Changed:
                ++changed;
                what = "changed, re-analysing";
                break;
            case SpanState::Captured:
                ++waiting;
                what = "captured";
                break;
            }
            if (spans.size() < 4)
                spans.add(formatTimelinePosition(st.timelineOrigin + s.start, st.sampleRate) + "-"
                          + formatTimelinePosition(st.timelineOrigin + s.end, st.sampleRate) + " " + what);
        }
        juce::String line = spans.joinIntoString("  ·  ");
        if (st.spans.size() > 4)
        {
            line << "  (" << static_cast<int>(st.spans.size()) << " spans: " << ready << " ready";
            if (analysing > 0)
                line << ", " << analysing << " analysing";
            if (changed > 0)
                line << ", " << changed << " changed";
            if (waiting > 0)
                line << ", " << waiting << " waiting";
            line << ")";
        }
        parts.add(line);
        if (st.analysis == plugin::AnalysisState::Failed)
            parts.add("Analysis failed");
    }
    if (st.droppedBlocks > 0)
        parts.add("Some audio was missed while the system was busy; it is captured on the next pass");
    if (recoveryNotice.isNotEmpty())
        parts.add(recoveryNotice);
    if (offlineFailures != 0)
        parts.add("Offline bounce: " + juce::String(static_cast<juce::int64>(offlineFailures)) + " block(s) rendered before processing finished");
    return parts.joinIntoString("  |  ");
}

namespace
{
SyncBadge syncBadgeOf(plugin::SyncState s)
{
    using S = plugin::SyncState;
    switch (s)
    {
    case S::IsLead: return SyncBadge::Lead;
    case S::Waiting:
    case S::Running: return SyncBadge::Aligning;
    case S::Aligned: return SyncBadge::Aligned;
    case S::InTime: return SyncBadge::InTime;
    case S::Failed: return SyncBadge::Failed;
    default: return SyncBadge::None;
    }
}
} // namespace

CaptureBackend::CaptureBackend(plugin::CaptureEngine& engine, const juce::String& trackName, plugin::VocalSync* sync, SyncHooks hooks)
    : engine_(engine), name_(trackName.isEmpty() ? juce::String(kUnnamedTrack) : trackName), sync_(sync), hooks_(std::move(hooks)),
      mix_(engine.core())
{
}

void CaptureBackend::setTrackName(const juce::String& name)
{
    const juce::String next = name.isEmpty() ? juce::String(kUnnamedTrack) : name;
    if (next == name_)
        return;
    name_ = next;
    nameChanges_.fetch_add(1);
}

CaptureBackend::~CaptureBackend()
{
    if (auditionSetByUs_)
        engine_.core().setAuditionOriginal(false); // never leave the plug-in on "original" after the editor closes
}

std::vector<TrackSnapshot> CaptureBackend::tracks()
{
    std::vector<TrackSnapshot> out;
    auto& core = engine_.core();
    const plugin::CaptureStatus st = engine_.status();
    const auto analysis = core.analysisFor(CaptureEngine::kModId);
    if (st.captured || analysis)
    {
        TrackSnapshot t;
        t.id = CaptureEngine::kModId;
        t.name = name_;
        t.sampleRate = analysis && analysis->audio ? analysis->audio->sampleRate : (st.sampleRate > 0 ? st.sampleRate : 48000.0);
        int64_t len = analysis && analysis->audio ? static_cast<int64_t>(analysis->audio->frames()) : 0;
        if (!st.spans.empty())
            len = std::max(len, st.spans.back().end);
        t.length = len;
        t.timelineOffset = st.timelineOrigin; // the capture's sample t is timeline sample origin + t
        const plugin::SourceStatus ss = core.sourceStatus(CaptureEngine::kSourceId);
        t.state = ss.state;
        t.progress = ss.progress;
        t.analysis = analysis;
        const auto edits = core.editSnapshot(t.id);
        t.editRevision = edits.revision;
        t.noteEdits = edits.noteEdits;
        t.canUndo = edits.canUndo;
        t.canRedo = edits.canRedo;
        t.outputPending = core.renderPending(t.id);
        t.muted = core.trackMuted(t.id);
        t.soloed = core.trackSoloed(t.id);
        if (sync_ != nullptr)
            t.syncBadge = syncBadgeOf(sync_->status().state);
        out.push_back(std::move(t));
    }
    mix_.setScope(out.empty() ? std::vector<std::string>{} : std::vector<std::string>{CaptureEngine::kModId});
    return out;
}

SyncView CaptureBackend::syncView()
{
    SyncView v;
    if (sync_ == nullptr)
        return v;
    const plugin::SyncSettings set = sync_->settings();
    const plugin::SyncStatus st = sync_->status();
    v.enabled = set.enabled;
    v.tightness = set.tightness;
    v.feel = set.feel;
    v.isLead = st.state == plugin::SyncState::IsLead;
    v.leadIsManual = st.leadIsManual;
    v.canMakeLead = engine_.status().captured;
    v.failed = st.state == plugin::SyncState::Failed;
    v.badge = syncBadgeOf(st.state);
    v.leadName = juce::String(st.leadName);
    v.otherPeers = st.otherPeers;
    v.line = juce::String(st.line());
    return v;
}

void CaptureBackend::setSyncValue(SyncControl c, double value)
{
    if (sync_ == nullptr)
        return;
    plugin::SyncSettings s = sync_->settings();
    switch (c)
    {
    case SyncControl::Align: s.enabled = value >= 0.5; break;
    case SyncControl::Tightness: s.tightness = juce::jlimit(0.0, 1.0, value); break;
    case SyncControl::Feel: s.feel = juce::jlimit(0.0, 1.0, value); break;
    }
    sync_->setSettings(s); // at once; the shell's parameter then carries the same value to the host
    if (hooks_.set)
        hooks_.set(c, c == SyncControl::Align ? (s.enabled ? 1.0 : 0.0) : value);
}

bool CaptureBackend::applyNoteEdit(const TrackId& id, const NoteEdit& e)
{
    EditOp op;
    op.type = OpType::SetNote;
    op.range = e.anchor;
    op.payload = encodeSetNote(e);
    return engine_.core().applyEdit(id, std::move(op)) != 0;
}

bool CaptureBackend::statusIsWarning()
{
    const plugin::CaptureStatus st = engine_.status();
    return st.rateMismatch || st.storeFailed || st.filesMissing || st.outOfRange || st.analysis == plugin::AnalysisState::Failed
           || engine_.core().offlineRenderFailures() != 0;
}

juce::String CaptureBackend::statusLine()
{
    auto& core = engine_.core();
    const juce::String notice = core.recoveryAvailable() ? recoveryNotice(core.recoveryReasons(), core.hasRecoveryCandidate()) : juce::String();
    return captureStatusLine(engine_.status(), notice, core.offlineRenderFailures());
}
} // namespace hvda::ui
