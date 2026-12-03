#include "Workspace.h"

#include "Inspector.h"
#include "LaneView.h"
#include "PianoRoll.h"
#include "Theme.h"
#include "Timeline.h"
#include "TopBar.h"
#include "TrackHeaders.h"

#include <algorithm>
#include <cmath>

namespace hvda::ui
{
Workspace::Workspace()
{
    topBar_ = std::make_unique<TopBar>(*this);
    headers_ = std::make_unique<TrackHeaders>(*this);
    ruler_ = std::make_unique<Timeline>(*this);
    roll_ = std::make_unique<PianoRoll>(*this);
    inspector_ = std::make_unique<Inspector>(*this);
    addAndMakeVisible(*topBar_);
    addAndMakeVisible(*headers_);
    addAndMakeVisible(*ruler_);
    addChildComponent(*roll_);
    addChildComponent(*inspector_);
    setOpaque(true);
    setSize(1100, 700);
}

Workspace::~Workspace()
{
    stopTimer();
    cancel_->store(true);
    pool_.removeAllJobs(true, 20000);
}

void Workspace::setBackend(WorkspaceBackend* backend)
{
    if (backend == backend_)
        return;
    stopTimer();
    if (backend_ != nullptr)
    {
        cancel_->store(true); // jobs read the old backend: stop them before it can go away
        pool_.removeAllJobs(true, 20000);
        cancel_ = std::make_shared<std::atomic<bool>>(false);
        pendingJobs_.store(0);
    }
    ++epoch_; // completions already queued for the old backend must not touch the counter or the new tracks
    backend_ = backend;
    tracks_.clear();
    lastGeneration_ = 0;
    if (backend_ != nullptr)
    {
        refresh();
        startTimerHz(30);
    }
    else
        syncChildren();
}

// ---------------------------------------------------------------------------------------------
// state

void Workspace::setMode(Mode m)
{
    if (m == mode_)
        return;
    mode_ = m; // the timeline is untouched: both modes read the same TimelineState
    scrollY_ = 0.0f;
    layoutAll();
    notifyViewChanged();
}

void Workspace::focusTrack(const TrackId& id)
{
    if (find(id) == nullptr)
        return;
    focused_ = id;
    selected_ = id;
    selectedNote_.reset();
    roll_->refit();
    notifyViewChanged();
}

void Workspace::selectTrack(const TrackId& id)
{
    if (find(id) == nullptr || selected_ == id)
        return;
    selected_ = id;
    notifyViewChanged();
}

void Workspace::setExpanded(const TrackId& id, bool on)
{
    if (auto* m = find(id))
    {
        m->expanded = on;
        layoutAll();
        notifyViewChanged();
    }
}

void Workspace::selectNote(const std::optional<SampleRange>& r)
{
    selectedNote_ = r;
    notifyViewChanged();
}

void Workspace::setPrefs(const Prefs& p)
{
    prefs_ = p;
    notifyViewChanged();
}

TrackModel* Workspace::find(const TrackId& id) const
{
    for (const auto& t : tracks_)
        if (t->snap.id == id)
            return t.get();
    return nullptr;
}

void Workspace::notifyViewChanged()
{
    topBar_->refreshState();
    inspector_->refreshState();
    repaint();
}

// ---------------------------------------------------------------------------------------------
// timeline

int64_t Workspace::extentStart() const
{
    int64_t lo = 0;
    bool any = false;
    for (const auto& t : tracks_)
    {
        lo = any ? std::min(lo, t->timelineStart()) : t->timelineStart();
        any = true;
    }
    return lo;
}

int64_t Workspace::extentEnd() const
{
    int64_t hi = 48000;
    for (const auto& t : tracks_)
        hi = std::max(hi, t->timelineEnd());
    return hi;
}

TimeAxis Workspace::timeMap() const
{
    TimeAxis m;
    m.viewStart = timeline_.viewStart;
    m.viewEnd = std::max(timeline_.viewEnd, timeline_.viewStart + 1);
    m.x0 = kGutter;
    m.x1 = std::max(kGutter + 1, contentWidth());
    return m;
}

void Workspace::setTimeline(const TimelineState& t)
{
    timeline_ = t;
    if (timeline_.viewEnd <= timeline_.viewStart)
        timeline_.viewEnd = timeline_.viewStart + 1;
    userSetView_ = true;
    repaint();
    for (auto& l : lanes_)
        l->repaint();
    roll_->repaint();
    ruler_->repaint();
}

void Workspace::setCursor(int64_t s)
{
    timeline_.cursor = s;
    for (auto& l : lanes_)
        l->repaint();
    roll_->repaint();
    ruler_->repaint();
}

void Workspace::zoom(double factor)
{
    const int64_t anchor = (timeline_.cursor >= timeline_.viewStart && timeline_.cursor <= timeline_.viewEnd)
                               ? timeline_.cursor
                               : timeline_.viewStart + timeline_.span() / 2;
    const double sr = tracks_.empty() ? 48000.0 : tracks_.front()->snap.sampleRate;
    const int64_t lo = std::min<int64_t>(extentStart(), timeline_.viewStart);
    const int64_t hi = std::max<int64_t>(extentEnd(), timeline_.viewEnd);
    const int64_t minSpan = std::max<int64_t>(64, static_cast<int64_t>(sr * 0.05));
    const int64_t maxSpan = std::max<int64_t>(hi - lo, minSpan);
    TimelineState next = zoomedAround(timeline_, factor, anchor, minSpan, maxSpan, lo, hi);
    next.cursor = timeline_.cursor;
    setTimeline(next);
}

void Workspace::scrollByFraction(double fraction)
{
    const int64_t d = static_cast<int64_t>(std::llround(static_cast<double>(timeline_.span()) * fraction));
    TimelineState next = timeline_;
    const int64_t lo = std::min<int64_t>(extentStart(), timeline_.viewStart);
    const int64_t hi = std::max<int64_t>(extentEnd(), timeline_.viewEnd);
    int64_t shift = d;
    if (next.viewStart + shift < lo)
        shift = lo - next.viewStart;
    if (next.viewEnd + shift > hi)
        shift = hi - next.viewEnd;
    next.viewStart += shift;
    next.viewEnd += shift;
    setTimeline(next);
}

void Workspace::fitToTracks()
{
    TimelineState next = timeline_;
    next.viewStart = extentStart();
    next.viewEnd = std::max(extentEnd(), next.viewStart + 1);
    setTimeline(next);
}

void Workspace::wheel(const juce::MouseEvent& e, const juce::MouseWheelDetails& w, bool pitchView)
{
    const float dy = w.isReversed ? -w.deltaY : w.deltaY;
    const float dx = w.isReversed ? -w.deltaX : w.deltaX;
    if (e.mods.isCommandDown() || e.mods.isCtrlDown())
    {
        zoom(std::exp(static_cast<double>(dy) * 1.5));
        return;
    }
    if (e.mods.isShiftDown() || std::abs(dx) > std::abs(dy))
    {
        scrollByFraction(-static_cast<double>(std::abs(dx) > std::abs(dy) ? dx : dy) * 0.5);
        return;
    }
    if (pitchView)
        roll_->scrollPitch(dy);
    else
        scrollRows(-dy * 120.0f);
}

void Workspace::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    wheel(e, w, mode_ == Mode::Pitch);
}

void Workspace::mouseMagnify(const juce::MouseEvent&, float scaleFactor)
{
    if (scaleFactor > 0.0f)
        zoom(static_cast<double>(scaleFactor));
}

// ---------------------------------------------------------------------------------------------
// layout

int Workspace::contentWidth() const
{
    return std::max(kGutter + 1, getWidth() - kHeaderW - (mode_ == Mode::Pitch ? kInspectorW : 0));
}

int Workspace::laneAreaHeight() const
{
    return std::max(0, getHeight() - kTopBarH - kRulerH);
}

juce::Rectangle<int> Workspace::laneArea() const
{
    return {kHeaderW, kTopBarH + kRulerH, contentWidth(), laneAreaHeight()};
}

std::vector<Workspace::Row> Workspace::rowLayout() const
{
    std::vector<Row> rows;
    const int n = static_cast<int>(tracks_.size());
    int y = 0;
    if (mode_ == Mode::Pitch)
    {
        for (int i = 0; i < n; ++i)
        {
            rows.push_back({y, kPitchRowH});
            y += kPitchRowH;
        }
        return rows;
    }
    const int base = std::clamp(laneAreaHeight() / std::max(1, n), 64, 120);
    for (const auto& t : tracks_)
    {
        const int h = t->expanded ? base * 2 : base;
        rows.push_back({y, h});
        y += h;
    }
    return rows;
}

int Workspace::rowsTotalHeight() const
{
    const auto r = rowLayout();
    return r.empty() ? 0 : r.back().y + r.back().h;
}

void Workspace::clampScroll()
{
    const float maxScroll = static_cast<float>(std::max(0, rowsTotalHeight() - laneAreaHeight()));
    scrollY_ = std::clamp(scrollY_, 0.0f, maxScroll);
}

void Workspace::scrollRows(float dy)
{
    const float before = scrollY_;
    scrollY_ += dy;
    clampScroll();
    if (scrollY_ != before)
        layoutAll();
}

void Workspace::resized()
{
    layoutAll();
}

void Workspace::layoutAll()
{
    auto b = getLocalBounds();
    topBar_->setBounds(b.removeFromTop(kTopBarH));
    clampScroll();
    const auto area = laneArea();
    ruler_->setBounds(area.getX(), kTopBarH, area.getWidth(), kRulerH);
    headers_->setBounds(0, kTopBarH + kRulerH, kHeaderW, area.getHeight());
    headers_->layoutRows();
    headers_->refreshState();
    const bool pitch = mode_ == Mode::Pitch;
    roll_->setVisible(pitch);
    inspector_->setVisible(pitch);
    if (pitch)
    {
        roll_->setBounds(area);
        inspector_->setBounds(area.getRight(), kTopBarH, kInspectorW, getHeight() - kTopBarH);
    }
    const auto rows = rowLayout();
    for (size_t i = 0; i < lanes_.size(); ++i)
    {
        const bool show = !pitch && i < rows.size();
        lanes_[i]->setVisible(show);
        if (show)
        {
            const int y = area.getY() + rows[i].y - static_cast<int>(scrollY_);
            lanes_[i]->setBounds(area.getX(), y, area.getWidth(), rows[i].h);
        }
    }
    topBar_->refreshState();
    repaint();
}

void Workspace::paint(juce::Graphics& g)
{
    g.fillAll(Theme::bg);
    g.setColour(Theme::panel);
    g.fillRect(0, kTopBarH, kHeaderW, kRulerH);
    if (tracks_.empty())
    {
        g.setColour(Theme::textDim);
        g.setFont(Theme::font(Theme::FontRole::Title));
        const auto a = laneArea();
        g.drawText("Waiting for audio", a.withHeight(a.getHeight() / 2).withTrimmedBottom(0), juce::Justification::centredBottom);
        g.setFont(Theme::font(Theme::FontRole::Body));
        g.setColour(Theme::textFaint);
        g.drawText("Regions on this track are analysed automatically. Notes appear here as soon as they are ready.",
                   a.withTrimmedTop(a.getHeight() / 2).withHeight(40), juce::Justification::centredTop);
    }
}

// ---------------------------------------------------------------------------------------------
// data

void Workspace::timerCallback()
{
    refreshIfChanged();
}

bool Workspace::refreshIfChanged()
{
    if (backend_ == nullptr)
        return false;
    bool building = pendingJobs_.load() > 0;
    for (const auto& t : tracks_)
        building = building || t->outputStale;
    if (backend_->generation() == lastGeneration_ && !building)
        return false;
    refresh();
    return true;
}

void Workspace::refresh()
{
    if (backend_ == nullptr)
        return;
    lastGeneration_ = backend_->generation(); // read before the snapshot: a change in between triggers another refresh
    auto snaps = backend_->tracks();

    std::vector<std::shared_ptr<TrackModel>> next;
    next.reserve(snaps.size());
    bool structure = snaps.size() != tracks_.size();
    for (size_t i = 0; i < snaps.size(); ++i)
    {
        std::shared_ptr<TrackModel> m;
        for (const auto& old : tracks_)
            if (old->snap.id == snaps[i].id)
                m = old;
        if (!m)
        {
            m = std::make_shared<TrackModel>();
            m->colour = Theme::laneColour(colourCounter_++);
            structure = true;
        }
        m->snap = std::move(snaps[i]);
        if (i >= tracks_.size() || tracks_[i]->snap.id != m->snap.id)
            structure = true;
        next.push_back(std::move(m));
    }
    tracks_ = std::move(next);

    if (find(selected_) == nullptr)
        selected_ = tracks_.empty() ? TrackId{} : tracks_.front()->snap.id;
    if (find(focused_) == nullptr)
    {
        focused_ = selected_;
        selectedNote_.reset();
    }
    if (!userSetView_ && !tracks_.empty())
    {
        timeline_.viewStart = extentStart();
        timeline_.viewEnd = std::max(extentEnd(), timeline_.viewStart + 1);
    }
    if (structure)
        syncChildren();
    startDerivedJobs();
    updateStatus();
    for (auto& l : lanes_)
        l->repaint();
    roll_->repaint();
    headers_->refreshState();
    topBar_->refreshState();
    inspector_->refreshState();
    repaint();
}

void Workspace::syncChildren()
{
    while (lanes_.size() > tracks_.size())
        lanes_.pop_back();
    while (lanes_.size() < tracks_.size())
    {
        lanes_.push_back(std::make_unique<LaneView>(*this, lanes_.size()));
        addChildComponent(*lanes_.back());
    }
    headers_->rebuild();
    layoutAll();
}

void Workspace::startDerivedJobs()
{
    for (const auto& mp : tracks_)
    {
        TrackModel& m = *mp;
        juce::WeakReference<Workspace> self(this);
        const TrackId id = m.snap.id;

        // Waveform / note / curve view of the analysis (never on the message thread).
        if (m.snap.analysis && m.snap.analysis.get() != m.viewFor)
        {
            m.viewFor = m.snap.analysis.get();
            m.view = nullptr;
            m.output = nullptr;
            m.outputFor = ~uint64_t{0};
            pendingJobs_.fetch_add(1);
            auto analysis = m.snap.analysis;
            auto cancel = cancel_;
            const uint64_t epoch = epoch_;
            pool_.addJob([self, id, analysis, cancel, epoch] {
                auto view = buildTrackView(*analysis, [cancel] { return cancel->load(); });
                if (cancel->load())
                    return;
                juce::MessageManager::callAsync([self, id, analysis, view, epoch] {
                    if (auto* ws = self.get(); ws != nullptr && ws->epoch_ == epoch)
                    {
                        ws->pendingJobs_.fetch_sub(1);
                        if (auto* t = ws->find(id); t != nullptr && t->viewFor == analysis.get())
                        {
                            t->view = view;
                            ws->startDerivedJobs(); // the output envelope needs the view
                            ws->notifyViewChanged();
                            for (auto& l : ws->lanes_)
                                l->repaint();
                            if (id == ws->focused_)
                                ws->roll_->refit();
                            ws->roll_->repaint();
                        }
                    }
                });
            });
        }

        // Output envelope: the processed audio, rebuilt after edits once their renders are done.
        if (m.snap.outputPending)
            m.outputStale = true;
        // a failed read is retried only once the backend reports a change (never in a tight loop)
        const bool retryFailedOutput = m.outputFailed && backend_->generation() != m.outputFailedGen;
        if (m.view && !m.outputBuilding && !m.snap.outputPending && (m.outputFor != m.snap.editRevision || m.outputStale || retryFailedOutput))
        {
            m.outputFor = m.snap.editRevision;
            m.outputStale = false;
            m.outputFailed = false;
            if (m.snap.editRevision == 0 && m.snap.noteEdits.empty())
            {
                m.output = m.view->original; // unedited: output == original
                continue;
            }
            m.outputBuilding = true;
            pendingJobs_.fetch_add(1);
            auto cancel = cancel_;
            WorkspaceBackend* be = backend_;
            const int64_t frames = m.snap.length;
            const uint64_t rev = m.snap.editRevision;
            const void* token = m.viewFor;
            const uint64_t epoch = epoch_;
            pool_.addJob([self, id, cancel, be, frames, rev, token, epoch] {
                auto out = PeakPyramid::build(
                    frames, [&](int64_t s, int n, float* dst) { return be->readOutput(id, s, n, dst); },
                    [cancel] { return cancel->load(); });
                if (cancel->load())
                    return;
                juce::MessageManager::callAsync([self, id, out, rev, token, epoch] {
                    if (auto* ws = self.get(); ws != nullptr && ws->epoch_ == epoch)
                    {
                        ws->pendingJobs_.fetch_sub(1);
                        if (auto* t = ws->find(id))
                        {
                            t->outputBuilding = false;
                            if (t->viewFor == token && out)
                            {
                                t->output = out;
                                if (t->snap.editRevision != rev)
                                    t->outputStale = true; // edited again while building
                            }
                            else if (!out)
                            {
                                t->outputFailed = true; // retried when the backend generation moves on
                                t->outputFailedGen = ws->backend_->generation();
                            }
                            for (auto& l : ws->lanes_)
                                l->repaint();
                        }
                    }
                });
            });
        }
    }
}

void Workspace::updateStatus()
{
    juce::String s;
    int analysing = 0, ready = 0, failed = 0;
    size_t notes = 0;
    const TrackModel* first = nullptr;
    for (const auto& t : tracks_)
    {
        switch (t->snap.state)
        {
        case plugin::AnalysisState::Ready:
            ++ready;
            if (t->snap.analysis)
                notes += t->snap.analysis->notes.size();
            break;
        case plugin::AnalysisState::Failed: ++failed; break;
        default:
            ++analysing;
            if (first == nullptr)
                first = t.get();
        }
    }
    if (analysing > 0 && first != nullptr)
    {
        const char* what = first->snap.state == plugin::AnalysisState::WaitingForAccess ? "Waiting for audio: "
                           : first->snap.state == plugin::AnalysisState::Queued         ? "Queued: "
                                                                                         : "Analysing ";
        s << what << first->snap.name;
        if (first->snap.state == plugin::AnalysisState::Reading || first->snap.state == plugin::AnalysisState::Analysing)
            s << " " << juce::roundToInt(first->snap.progress * 100.0f) << "%";
        if (analysing > 1)
            s << "  (+" << (analysing - 1) << " more)";
    }
    else if (failed > 0)
        s << "Analysis failed for " << failed << (failed == 1 ? " track" : " tracks");
    else if (!tracks_.empty())
        s << juce::String(static_cast<juce::int64>(notes)) << " notes in " << ready << (ready == 1 ? " track" : " tracks");
    if (backend_ != nullptr)
    {
        const juce::String extra = backend_->statusLine();
        if (extra.isNotEmpty())
            s << (s.isEmpty() ? "" : "   |   ") << extra;
    }
    status_ = s;
}

bool Workspace::setNotePitchOffset(const TrackId& id, const SampleRange& note, float cents)
{
    if (backend_ == nullptr)
        return false;
    NoteEdit e;
    if (auto* m = find(id))
        if (auto* cur = m->editFor(note))
            e = *cur;
    e.anchor = note;
    e.pitchCents = cents;
    const bool ok = backend_->applyNoteEdit(id, e);
    if (ok)
        refresh();
    return ok;
}

bool Workspace::undoSelected()
{
    if (backend_ == nullptr || selected_.empty())
        return false;
    const bool ok = backend_->undo(selected_);
    if (ok)
        refresh();
    return ok;
}

bool Workspace::redoSelected()
{
    if (backend_ == nullptr || selected_.empty())
        return false;
    const bool ok = backend_->redo(selected_);
    if (ok)
        refresh();
    return ok;
}
} // namespace hvda::ui
