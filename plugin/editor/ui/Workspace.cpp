#include "Workspace.h"

#include "Inspector.h"
#include "LaneView.h"
#include "PianoRoll.h"
#include "StatusBar.h"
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
    setLookAndFeel(&lookAndFeel_);
    topBar_ = std::make_unique<TopBar>(*this);
    headers_ = std::make_unique<TrackHeaders>(*this);
    ruler_ = std::make_unique<Timeline>(*this);
    roll_ = std::make_unique<PianoRoll>(*this);
    inspector_ = std::make_unique<Inspector>(*this);
    statusBar_ = std::make_unique<StatusBar>();
    laneHolder_.setInterceptsMouseClicks(false, true);
    addAndMakeVisible(*topBar_);
    laneHolder_.setOpaque(true); // the lanes fill it exactly
    addChildComponent(laneHolder_);
    addChildComponent(*headers_);
    addChildComponent(*ruler_);
    addChildComponent(*roll_);
    addAndMakeVisible(*inspector_);
    addAndMakeVisible(*statusBar_);
    // The panels around the screen change rarely: keep them as bitmaps while the screen repaints.
    topBar_->setBufferedToImage(true);
    inspector_->setBufferedToImage(true);
    statusBar_->setBufferedToImage(true);
    setOpaque(true);
    setSize(1100, 700);
}

Workspace::~Workspace()
{
    stopTimer();
    cancel_->store(true);
    pool_.removeAllJobs(true, 20000);
    setLookAndFeel(nullptr);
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
    {
        status_.clear();
        syncChildren();
        updateStatusBar();
    }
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
    if (find(id) == nullptr || (selected_ == id && focused_ == id))
        return;
    focusTrack(id);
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
    headers_->refreshState();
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
    m.x1 = std::max(kGutter + 1, contentWidth() - kTimePad);
    return m;
}

void Workspace::setTimeline(const TimelineState& t)
{
    timeline_ = t;
    if (timeline_.viewEnd <= timeline_.viewStart)
        timeline_.viewEnd = timeline_.viewStart + 1;
    userSetView_ = true;
    repaintTimeViews();
}

void Workspace::setCursor(int64_t s)
{
    timeline_.cursor = s;
    repaintTimeViews();
}

void Workspace::repaintTimeViews()
{
    for (auto& l : lanes_)
        l->repaint();
    roll_->repaint();
    ruler_->repaint();
    repaint(frame().editorHeader); // the playhead crosses it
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
    wheel(e, w, e.getEventRelativeTo(this).y >= frame().editorHeader.getY());
}

void Workspace::mouseMagnify(const juce::MouseEvent&, float scaleFactor)
{
    if (scaleFactor > 0.0f)
        zoom(static_cast<double>(scaleFactor));
}

// ---------------------------------------------------------------------------------------------
// layout

juce::Rectangle<int> Workspace::screenBounds() const
{
    const bool wide = getWidth() >= 1000;
    const int margin = wide ? 28 : 18, panelW = wide ? 234 : 216, gap = wide ? 20 : 18;
    return {margin, kTopBarH, std::max(kGutter + 2, getWidth() - 2 * margin - gap - panelW),
            std::max(kRulerH + kEditorHeaderH, getHeight() - kTopBarH - statusH_)};
}

int Workspace::measureStatusHeight() const
{
    return statusBar_->heightFor(getWidth() - 2 * (getWidth() >= 1000 ? 28 : 18));
}

int Workspace::contentWidth() const
{
    return screenBounds().getWidth();
}

int Workspace::laneCap() const
{
    const int room = std::max(0, screenBounds().getHeight() - kRulerH - kEditorHeaderH);
    return mode_ == Mode::Pitch ? room * 3 / 10 : room / 2;
}

int Workspace::laneAreaHeight() const
{
    return std::min(rowsTotalHeight(), laneCap());
}

Workspace::Frame Workspace::frame() const
{
    Frame f;
    const bool wide = getWidth() >= 1000;
    f.margin = wide ? 28 : 18;
    f.screen = screenBounds();
    auto s = f.screen;
    f.ruler = s.removeFromTop(kRulerH);
    f.lanes = s.removeFromTop(laneAreaHeight());
    f.editorHeader = s.removeFromTop(kEditorHeaderH);
    f.editor = s;
    const int panelX = f.screen.getRight() + (wide ? 20 : 18);
    f.panel = {panelX, kTopBarH, getWidth() - f.margin - panelX, f.screen.getHeight()};
    f.status = {f.margin, f.screen.getBottom() + 8, getWidth() - 2 * f.margin, getHeight() - f.screen.getBottom() - 8};
    return f;
}

juce::Rectangle<int> Workspace::laneArea() const
{
    return frame().lanes;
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
            rows.push_back({y, kCompactRowH});
            y += kCompactRowH;
        }
        return rows;
    }
    const int tallest = std::clamp(screenBounds().getHeight() / 8, 74, 150); // big windows get taller lanes
    const int base = std::clamp(laneCap() / std::max(1, n), 46, tallest);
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
    statusH_ = measureStatusHeight();
    clampScroll();
    const Frame f = frame();
    const bool any = !tracks_.empty();
    topBar_->setBounds(0, 0, getWidth(), kTopBarH - 10);
    topBar_->resized();
    inspector_->setBounds(f.panel);
    statusBar_->setBounds(f.status);
    ruler_->setVisible(any);
    ruler_->setBounds(f.ruler);
    laneHolder_.setVisible(any);
    laneHolder_.setBounds(f.lanes);
    headers_->setVisible(any);
    headers_->setBounds(f.lanes.withWidth(kGutter));
    headers_->layoutRows();
    headers_->refreshState();
    roll_->setVisible(any);
    roll_->setBounds(f.editor);
    const auto rows = rowLayout();
    for (size_t i = 0; i < lanes_.size(); ++i)
    {
        const bool show = i < rows.size();
        lanes_[i]->setVisible(show);
        if (show)
            lanes_[i]->setBounds(0, rows[i].y - static_cast<int>(scrollY_), f.lanes.getWidth(), rows[i].h);
    }
    topBar_->refreshState();
    repaint();
}

// ---------------------------------------------------------------------------------------------
// paint

void Workspace::paintChrome(juce::Graphics& g)
{
    // The faceplate and bezel are scaled once per layout, then blitted.
    float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    if (static_cast<double>(getWidth()) * getHeight() * scale * scale > 12.0e6)
        scale = 1.0f;
    const int w = juce::roundToInt(static_cast<float>(getWidth()) * scale), h = juce::roundToInt(static_cast<float>(getHeight()) * scale);
    if (w <= 0 || h <= 0)
        return;
    const auto screenArea = screenBounds();
    if (chrome_.getWidth() != w || chrome_.getHeight() != h || chromeScreen_ != screenArea)
    {
        chromeScreen_ = screenArea;
        chrome_ = juce::Image(juce::Image::ARGB, w, h, true);
        juce::Graphics c(chrome_);
        c.fillAll(Theme::bg);
        c.addTransform(juce::AffineTransform::scale(scale));
        c.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
        c.drawImage(skin_->faceplate, getLocalBounds().toFloat(), juce::RectanglePlacement::stretchToFit);
        for (const int x : {14, getWidth() - 14})
            for (const int y : {14, getHeight() - 14})
                Skin::drawCentred(c, skin_->screw, {static_cast<float>(x), static_cast<float>(y)});
        c.setColour(Theme::screen);
        c.fillRect(screenArea);
        skin_->drawBezel(c, screenArea);
    }
    g.setImageResamplingQuality(juce::Graphics::lowResamplingQuality); // 1:1, nothing to filter
    g.drawImageTransformed(chrome_, juce::AffineTransform::scale(1.0f / scale));
    g.setImageResamplingQuality(juce::Graphics::mediumResamplingQuality);
}

void Workspace::paintEditorHeader(juce::Graphics& g, juce::Rectangle<int> r) const
{
    g.setColour(Theme::panel);
    g.fillRect(r);
    g.setColour(Theme::hairline);
    g.fillRect(r.withHeight(1));
    const TrackModel* t = find(focused_);
    if (t == nullptr)
        return;
    g.setColour(Theme::text);
    g.setFont(Theme::din(15.0f));
    g.drawText(t->snap.name, r.getX() + 16, r.getY(), kGutter - 24, r.getHeight(), juce::Justification::centredLeft, true);
    g.setColour(Theme::text);
    g.setFont(Theme::din(12.0f));
    g.drawText("PITCH", r.getX() + kGutter, r.getY(), 60, r.getHeight(), juce::Justification::centredLeft, false);
    g.setColour(Theme::textFaint);
    g.setFont(Theme::din(11.0f));
    g.drawText(t->snap.noteEdits.empty() ? "drag a note to retune, double-click to reset" : "dashed line: pitch as sung",
               r.withTrimmedLeft(kGutter + 60).withTrimmedRight(12), juce::Justification::centredRight, true);

    if (timeline_.cursor >= timeline_.viewStart && timeline_.cursor <= timeline_.viewEnd)
    {
        g.setColour(Theme::text.withAlpha(0.85f));
        g.fillRect(static_cast<float>(r.getX() + timeMap().sampleToX(timeline_.cursor)) - 0.7f, static_cast<float>(r.getY()), 1.4f,
                   static_cast<float>(r.getHeight()));
    }
}

void Workspace::paint(juce::Graphics& g)
{
    paintChrome(g);
    const Frame f = frame();
    if (tracks_.empty())
    {
        auto a = f.screen.reduced(40);
        auto top = a.removeFromTop(a.getHeight() / 2);
        g.setColour(Theme::text);
        g.setFont(Theme::display(28.0f));
        g.drawText("WAITING FOR AUDIO", top, juce::Justification::centredBottom, false);
        g.setColour(Theme::textDim);
        g.setFont(Theme::din(13.0f));
        g.drawFittedText("Regions on this track are analysed automatically. Notes appear here as soon as they are ready.",
                         a.withTrimmedTop(10).removeFromTop(48), juce::Justification::centredTop, 2);
        return;
    }
    paintEditorHeader(g, f.editorHeader);
}

void Workspace::paintOverChildren(juce::Graphics& g)
{
    // The bezel's shadow on the glass (the frame itself is part of the cached chrome).
    const auto r = screenBounds().toFloat();
    const auto shade = [&](juce::Rectangle<float> strip, juce::Point<float> from, juce::Point<float> to, float alpha) {
        if (!g.getClipBounds().toFloat().intersects(strip))
            return;
        g.setGradientFill(juce::ColourGradient(juce::Colours::black.withAlpha(alpha), from, juce::Colours::transparentBlack, to, false));
        g.fillRect(strip);
    };
    shade(r.withHeight(8.0f), r.getTopLeft(), r.getTopLeft().translated(0.0f, 8.0f), 0.55f);
    shade(r.withWidth(6.0f), r.getTopLeft(), r.getTopLeft().translated(6.0f, 0.0f), 0.45f);
    shade(r.withTrimmedLeft(r.getWidth() - 4.0f), r.getTopRight(), r.getTopRight().translated(-4.0f, 0.0f), 0.3f);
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
    if (focused_ != selected_) // the pitch editor always shows the selected take
    {
        focused_ = selected_;
        selectedNote_.reset();
        roll_->refit();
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
    updateStatusBar();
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
        laneHolder_.addChildComponent(*lanes_.back());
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

void Workspace::setPeerStatus(const juce::String& text)
{
    if (text == peers_)
        return;
    peers_ = text;
    updateStatusBar();
}

void Workspace::updateStatusBar()
{
    bool failed = backend_ != nullptr && backend_->statusIsWarning(), busy = tracks_.empty();
    for (const auto& t : tracks_)
    {
        failed = failed || t->snap.state == plugin::AnalysisState::Failed;
        busy = busy || t->snap.state != plugin::AnalysisState::Ready;
    }
    if (statusBar_->setText(status_, peers_, failed ? Theme::warn : busy ? Theme::textDim : Theme::ok)
        && measureStatusHeight() != statusH_)
        layoutAll();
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

juce::PopupMenu Workspace::recoveryMenu() const
{
    juce::PopupMenu m;
    m.addItem(1, "Restore the recovery copy", backend_ != nullptr && backend_->recoveryHasCopy());
    m.addItem(2, "Keep the current session");
    return m;
}

bool Workspace::acceptRecovery()
{
    if (backend_ == nullptr || !backend_->recoveryAvailable())
        return false;
    const bool ok = backend_->acceptRecovery();
    refresh();
    return ok;
}

void Workspace::dismissRecovery()
{
    if (backend_ == nullptr)
        return;
    backend_->dismissRecovery();
    refresh();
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
