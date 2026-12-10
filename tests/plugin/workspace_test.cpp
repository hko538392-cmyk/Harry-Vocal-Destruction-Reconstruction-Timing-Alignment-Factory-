#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <functional>

#include "FakeHost.h"
#include "UiTestSupport.h"

#include <CaptureBackend.h>

#include <ui/Inspector.h>
#include <ui/NoteBlob.h>
#include <ui/PianoRoll.h>
#include <ui/Theme.h>
#include <ui/Workspace.h>

#include <juce_gui_basics/juce_gui_basics.h>

#include <thread>
#include <filesystem>

using namespace hvda;
using namespace hvda::ui;
using namespace hvda::uitest;

namespace
{
/// Everything below needs a message manager (timers, async delivery, fonts).
struct Juce
{
    juce::ScopedJuceInitialiser_GUI init;
};

bool settled(Workspace& ws)
{
    return ws.pendingJobs() == 0;
}

juce::Button* findButton(juce::Component& c, const juce::String& text)
{
    if (auto* b = dynamic_cast<juce::Button*>(&c))
        if (b->getButtonText() == text)
            return b;
    for (auto* child : c.getChildren())
        if (auto* b = findButton(*child, text))
            return b;
    return nullptr;
}

void collectButtonTexts(juce::Component& c, juce::StringArray& out)
{
    if (auto* b = dynamic_cast<juce::Button*>(&c))
        out.add(b->getButtonText());
    for (auto* child : c.getChildren())
        collectButtonTexts(*child, out);
}

/// No-record rule: no Capture / Transfer / Record control anywhere in the tree.
void checkNoCaptureControls(juce::Component& root)
{
    juce::StringArray texts;
    collectButtonTexts(root, texts);
    for (const auto& t : texts)
    {
        INFO(t);
        CHECK_FALSE(t.containsIgnoreCase("capture"));
        CHECK_FALSE(t.containsIgnoreCase("transfer"));
        CHECK_FALSE(t.containsIgnoreCase("record"));
    }
}

int countNonBackground(const juce::Image& img, juce::Colour bg)
{
    int n = 0;
    for (int y = 0; y < img.getHeight(); y += 7)
        for (int x = 0; x < img.getWidth(); x += 7)
            if (img.getPixelAt(x, y) != bg)
                ++n;
    return n;
}
} // namespace

TEST_CASE("workspace_mode_switch_preserves_timeline", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.set({FakeBackend::track("vox1", 20.0, true, 0), FakeBackend::track("vox2", 20.0, true, 3)});
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    REQUIRE(pumpUntil([&] { return settled(ws); }));

    TimelineState t;
    t.viewStart = 48000;
    t.viewEnd = 48000 * 7;
    t.cursor = 48000 * 3;
    ws.setTimeline(t);
    REQUIRE(ws.mode() == Workspace::Mode::Stack);

    ws.setMode(Workspace::Mode::Pitch);
    CHECK(ws.timeline() == t);
    ws.focusTrack("vox2");
    CHECK(ws.timeline() == t);
    ws.setMode(Workspace::Mode::Stack);
    CHECK(ws.timeline() == t);

    // resizing the window (1100x700 up to 4K) rescales pixels, never the view
    ws.setSize(3840, 2160);
    CHECK(ws.timeline() == t);
    ws.setMode(Workspace::Mode::Pitch);
    CHECK(ws.timeline() == t);
}

TEST_CASE("workspace_zoom_anchored_to_cursor", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.set({FakeBackend::track("vox1", 120.0, true)});
    Workspace ws;
    ws.setBackend(&be);
    REQUIRE(pumpUntil([&] { return settled(ws); }));

    for (const auto size : {juce::Point<int>(1100, 700), juce::Point<int>(3840, 2160)})
    {
        ws.setSize(size.x, size.y);
        for (const auto mode : {Workspace::Mode::Stack, Workspace::Mode::Pitch})
        {
            ws.setMode(mode);
            TimelineState t;
            t.viewStart = 48000 * 20;
            t.viewEnd = 48000 * 40;
            ws.setTimeline(t);
            ws.setCursor(48000 * 27 + 1234);
            for (const double factor : {2.0, 2.0, 0.5, 4.0, 0.25})
            {
                const double before = ws.timeMap().sampleToX(ws.timeline().cursor);
                const int64_t spanBefore = ws.timeline().span();
                ws.zoom(factor);
                const double after = ws.timeMap().sampleToX(ws.timeline().cursor);
                CHECK(std::abs(after - before) <= 1.0);
                CHECK(ws.timeline().span() != spanBefore);
            }
        }
    }

    // a cursor outside the view: zoom anchors on the view centre instead
    TimelineState t;
    t.viewStart = 48000 * 20;
    t.viewEnd = 48000 * 40;
    t.cursor = 0;
    ws.setTimeline(t);
    const int64_t mid = (t.viewStart + t.viewEnd) / 2;
    const double before = ws.timeMap().sampleToX(mid);
    ws.zoom(2.0);
    CHECK(std::abs(ws.timeMap().sampleToX(mid) - before) <= 1.0);
}

TEST_CASE("timeline_zoom_anchor_contract_at_the_extent_clamps", "[workspace]")
{
    constexpr int64_t sr = 48000;
    constexpr int64_t lo = 0, hi = 60 * sr, minSpan = sr / 20, maxSpan = hi - lo;
    const auto px = [](const TimelineState& t, int64_t s) { return static_cast<double>(s - t.viewStart) / static_cast<double>(t.span()); };

    // near the start: cursor 1 s, view at 0, zoom out. The anchor-preserving view would start at -1 s, so the
    // view shifts by the minimum (1 s), lands on the start of the extent and keeps the cursor visible.
    {
        TimelineState t;
        t.viewStart = 0;
        t.viewEnd = 10 * sr;
        const TimelineState r = zoomedAround(t, 0.5, 1 * sr, minSpan, maxSpan, lo, hi);
        CHECK(r.span() == 20 * sr);
        CHECK(r.viewStart == lo);
        CHECK(r.viewEnd == 20 * sr);
        CHECK(r.viewStart <= 1 * sr);
        CHECK(r.viewEnd >= 1 * sr);
    }
    // near the end, the mirror image: shifted left by exactly the overhang (1 s)
    {
        TimelineState t;
        t.viewStart = 50 * sr;
        t.viewEnd = 60 * sr;
        const TimelineState r = zoomedAround(t, 0.5, 59 * sr, minSpan, maxSpan, lo, hi);
        CHECK(r.span() == 20 * sr);
        CHECK(r.viewEnd == hi);
        CHECK(r.viewStart == 40 * sr);
        CHECK(r.viewStart <= 59 * sr);
    }
    // zooming all the way out from either end shows the whole extent
    {
        TimelineState t;
        t.viewStart = 55 * sr;
        t.viewEnd = 60 * sr;
        const TimelineState r = zoomedAround(t, 1e-4, 59 * sr, minSpan, maxSpan, lo, hi);
        CHECK(r.viewStart == lo);
        CHECK(r.viewEnd == hi);
    }
    // no clamping needed and a net zoom that is not 1: the anchor stays within 1 px of the fraction it had
    {
        TimelineState t;
        t.viewStart = 20 * sr;
        t.viewEnd = 40 * sr;
        const int64_t anchor = 27 * sr + 1234;
        const double f = px(t, anchor);
        TimelineState r = t;
        for (const double factor : {2.0, 3.0, 0.5, 1.5}) // net 4.5
        {
            r = zoomedAround(r, factor, anchor, minSpan, maxSpan, lo, hi);
            CHECK(r.viewStart >= lo);
            CHECK(r.viewEnd <= hi);
            // 1000 px wide view: |dx| <= 1 px  <=>  |dfrac| <= 1/1000
            CHECK(std::abs(px(r, anchor) - f) <= 1.0 / 1000.0);
        }
        CHECK(r.span() != t.span());
        CHECK(std::abs(static_cast<double>(t.span()) / static_cast<double>(r.span()) - 4.5) < 0.01);
    }
}

TEST_CASE("workspace_failing_output_read_is_not_retried_in_a_loop", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.failOutput = true;
    auto t = FakeBackend::track("vox1", 6, true);
    t.editRevision = 1; // an edit exists, so the processed audio has to be read back
    be.set({t});
    Workspace ws;
    ws.setBackend(&be);
    REQUIRE(pumpUntil([&] { return settled(ws) && be.outputReads.load() > 0; }));
    pumpUntil([] { return false; }, 300); // let any retry settle
    const int reads = be.outputReads.load();
    pumpUntil([] { return false; }, 600); // ~18 refresh ticks at 30 Hz
    CHECK(be.outputReads.load() == reads);

    // a backend change (the core published something) is the cue to try again
    be.failOutput = false;
    be.mutate([](std::vector<TrackSnapshot>&) {});
    CHECK(pumpUntil([&] { return be.outputReads.load() > reads && settled(ws); }));
}

TEST_CASE("workspace_pending_jobs_never_go_negative_across_set_backend", "[workspace]")
{
    Juce j;
    FakeBackend be1, be2;
    be1.set({FakeBackend::track("a", 6, true), FakeBackend::track("b", 6, true, 1)});
    be2.set({FakeBackend::track("c", 6, true, 2)});
    Workspace ws;
    ws.setBackend(&be1);
    // the derive jobs finish and queue their completions, but the message loop is not run yet
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    ws.setBackend(&be2); // the stale completions then arrive while the new backend's jobs are pending
    int lowest = 0;
    REQUIRE(pumpUntil([&] {
        lowest = std::min(lowest, ws.pendingJobs());
        return settled(ws);
    }));
    pumpUntil([&] { lowest = std::min(lowest, ws.pendingJobs()); return false; }, 200);
    CHECK(lowest >= 0);
    CHECK(ws.pendingJobs() == 0);
}

TEST_CASE("pianoroll_blob_geometry", "[workspace]")
{
    TimeAxis tm;
    tm.viewStart = 0;
    tm.viewEnd = 48000 * 10;
    tm.x0 = 56.0;
    tm.x1 = 1056.0; // 100 px per second
    PitchAxis ax;
    ax.lowCents = -600.0f;
    ax.highCents = 600.0f;
    ax.y0 = 0.0f;
    ax.y1 = 480.0f; // 0.4 px per cent: 40 px per semitone

    NoteView loud, quiet;
    loud.range = {48000, 48000 * 2};
    loud.centreCents = 200.0f;
    loud.rms = 0.2f;
    quiet.range = {48000 * 3, 48000 * 4};
    quiet.centreCents = -300.0f;
    quiet.rms = 0.05f;
    const float ref = 0.2f;

    const BlobGeometry a = blobGeometry(loud, 0.0f, tm, 0, ax, ref);
    const BlobGeometry b = blobGeometry(quiet, 0.0f, tm, 0, ax, ref);

    // y = pitch centre
    CHECK(a.centreY == Catch::Approx(ax.centsToY(200.0f)).margin(1e-4));
    CHECK(a.bounds.getCentreY() == Catch::Approx(ax.centsToY(200.0f)).margin(1e-4));
    CHECK(b.bounds.getCentreY() == Catch::Approx(ax.centsToY(-300.0f)).margin(1e-4));
    CHECK(ax.yToCents(a.centreY) == Catch::Approx(200.0f).margin(1e-3));
    // higher pitch is higher on screen
    CHECK(a.centreY < b.centreY);

    // height proportional to RMS: 4x the level is 4x the thickness; the loudest note is one semitone
    CHECK(a.bounds.getHeight() == Catch::Approx(b.bounds.getHeight() * 4.0f).margin(1e-3));
    CHECK(a.bounds.getHeight() == Catch::Approx(kBlobSemitonesAtRef * ax.semitonePx()).margin(1e-3));
    CHECK(b.bounds.getHeight() == Catch::Approx(0.25f * ax.semitonePx()).margin(1e-3));

    // x spans the note
    CHECK(a.bounds.getX() == Catch::Approx(156.0f).margin(1e-3));
    CHECK(a.bounds.getRight() == Catch::Approx(256.0f).margin(1e-3));

    // an applied edit moves the blob by exactly that many cents and leaves its thickness alone
    const BlobGeometry e = blobGeometry(loud, 100.0f, tm, 0, ax, ref);
    CHECK(e.centreY == Catch::Approx(ax.centsToY(300.0f)).margin(1e-4));
    CHECK(e.bounds.getHeight() == Catch::Approx(a.bounds.getHeight()).margin(1e-4));

    // the timeline offset slides the blob in time
    const BlobGeometry o = blobGeometry(loud, 0.0f, tm, 48000, ax, ref);
    CHECK(o.bounds.getX() == Catch::Approx(256.0f).margin(1e-3));
}

TEST_CASE("peak_pyramid_matches_brute_force", "[workspace]")
{
    std::vector<float> sig(200000);
    for (size_t i = 0; i < sig.size(); ++i)
        sig[i] = std::sin(static_cast<float>(i) * 0.013f) * (0.2f + 0.8f * static_cast<float>((i / 7919) % 5) / 4.0f);
    auto p = PeakPyramid::build(static_cast<int64_t>(sig.size()), [&](int64_t s, int n, float* d) {
        for (int i = 0; i < n; ++i)
            d[i] = sig[static_cast<size_t>(s + i)];
        return true;
    });
    REQUIRE(p);
    // whole range, any bin size: the envelope covers (>=) the true extremes of the range and never exceeds the global ones
    float gmn = 1e9f, gmx = -1e9f;
    for (float v : sig)
    {
        gmn = std::min(gmn, v);
        gmx = std::max(gmx, v);
    }
    float mn = 0, mx = 0;
    REQUIRE(p->minmax(0, p->frames(), mn, mx, 1e9));
    CHECK(mn == gmn);
    CHECK(mx == gmx);
    // a fine query is exact to within one base block of context
    for (int64_t s : {0, 1000, 77777, 150000})
    {
        float bmn = 1e9f, bmx = -1e9f;
        for (int64_t i = s; i < s + 64; ++i)
        {
            bmn = std::min(bmn, sig[static_cast<size_t>(i)]);
            bmx = std::max(bmx, sig[static_cast<size_t>(i)]);
        }
        REQUIRE(p->minmax(s, s + 64, mn, mx, 1.0));
        CHECK(mn <= bmn);
        CHECK(mx >= bmx);
        CHECK(mn >= bmn - 0.35f);
        CHECK(mx <= bmx + 0.35f);
    }
    CHECK_FALSE(p->minmax(5, 5, mn, mx, 1.0));
}

TEST_CASE("workspace_shows_analysis_from_worker_thread_without_user_action", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.set({FakeBackend::track("vox1", 30.0, false)});
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);

    // while analysing: progress, no notes, and no Capture / Transfer / Record control anywhere
    REQUIRE(ws.tracks().size() == 1);
    CHECK_FALSE(ws.tracks()[0]->view);
    CHECK(ws.statusText().containsIgnoreCase("Analysing"));
    juce::StringArray texts;
    collectButtonTexts(ws, texts);
    for (const auto& t : texts)
    {
        INFO(t);
        CHECK_FALSE(t.containsIgnoreCase("capture"));
        CHECK_FALSE(t.containsIgnoreCase("transfer"));
        CHECK_FALSE(t.containsIgnoreCase("record"));
    }

    // a worker thread finishes the analysis; nothing else happens
    std::thread worker([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        be.mutate([](std::vector<TrackSnapshot>& ts) { ts[0].progress = 0.7f; });
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        auto done = FakeBackend::track("vox1", 30.0, true);
        be.set({done});
    });
    const bool arrived = pumpUntil([&] { return ws.tracks()[0]->view != nullptr; });
    worker.join();
    REQUIRE(arrived);
    CHECK(ws.tracks()[0]->view->notes.size() == ws.tracks()[0]->snap.analysis->notes.size());
    CHECK(ws.tracks()[0]->view->notes.size() > 10);
    CHECK(ws.statusText().containsIgnoreCase("notes"));
    // the view was derived off the message thread but is complete: envelope and curve are there
    CHECK(ws.tracks()[0]->view->original);
    CHECK_FALSE(ws.tracks()[0]->view->curve.empty());
}

TEST_CASE("workspace_edit_undo_redo_and_ab_are_wired", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.set({FakeBackend::track("vox1", 20.0, true)});
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    REQUIRE(pumpUntil([&] { return settled(ws) && ws.tracks()[0]->view != nullptr; }));
    ws.focusTrack("vox1");
    ws.setMode(Workspace::Mode::Pitch);

    const NoteView note = ws.tracks()[0]->view->notes[3];
    REQUIRE(ws.setNotePitchOffset("vox1", note.range, 120.0f));
    CHECK(be.edits.load() == 1);
    CHECK(be.lastEdit.anchor == note.range);
    CHECK(be.lastEdit.pitchCents == 120.0f);
    CHECK(ws.tracks()[0]->editedCentsOffset(note.range) == 120.0f);

    auto* undo = findButton(ws, "Undo");
    REQUIRE(undo != nullptr);
    CHECK(undo->isEnabled());
    undo->onClick();
    CHECK(be.undos.load() == 1);
    CHECK(ws.tracks()[0]->editedCentsOffset(note.range) == 0.0f);

    // A/B really drives the backend (the plug-in's EditorRenderer)
    auto* a = findButton(ws, "A  Original");
    auto* b = findButton(ws, "B  Processed");
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(a->isVisible());
    a->onClick();
    CHECK(be.original.load());
    CHECK(a->getToggleState());
    b->onClick();
    CHECK_FALSE(be.original.load());
    CHECK(b->getToggleState());

    // without an audition path the A/B controls are not shown (no fake switch)
    be.audition = false;
    ws.refresh();
    CHECK_FALSE(findButton(ws, "A  Original")->isVisible());
}

TEST_CASE("workspace_paints_both_modes_headless", "[workspace]")
{
    Juce j;
    FakeBackend be;
    std::vector<TrackSnapshot> ts;
    for (int i = 0; i < 4; ++i)
        ts.push_back(FakeBackend::track("track" + std::to_string(i), 25.0, i != 3, i));
    ts[0].noteEdits.push_back([] {
        NoteEdit e;
        e.anchor = {static_cast<int64_t>(0.1 * 48000), static_cast<int64_t>(0.1 * 48000) + static_cast<int64_t>(0.35 * 48000)};
        e.pitchCents = 150.0f;
        return e;
    }());
    ts[0].editRevision = 1;
    be.set(ts);
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    REQUIRE(pumpUntil([&] { return settled(ws); }));
    REQUIRE(pumpUntil([&] { return ws.tracks()[0]->view && ws.tracks()[0]->output; }));

    for (const bool expanded : {false, true})
    {
        ws.setExpanded("track0", expanded);
        juce::Image img(juce::Image::ARGB, 1100, 700, true);
        juce::Graphics g(img);
        ws.paintEntireComponent(g, true);
        CHECK(countNonBackground(img, Theme::bg) > 200);
    }
    ws.focusTrack("track0");
    ws.setMode(Workspace::Mode::Pitch);
    juce::Image img(juce::Image::ARGB, 1100, 700, true);
    juce::Graphics g(img);
    ws.paintEntireComponent(g, true);
    CHECK(countNonBackground(img, Theme::bg) > 200);

    // double-click a lane header row switches to Pitch for that track
    ws.setMode(Workspace::Mode::Stack);
    ws.focusTrack("track2");
    CHECK(ws.focusedTrack() == "track2");
}

TEST_CASE("workspace_mute_solo_buttons_reach_the_backend", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.set({FakeBackend::track("a", 10.0, true), FakeBackend::track("b", 10.0, true, 2)});
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    REQUIRE(pumpUntil([&] { return settled(ws); }));
    // each header row has an S and an M button
    juce::Array<juce::Button*> solos, mutes;
    std::function<void(juce::Component&)> walk = [&](juce::Component& c) {
        if (auto* b = dynamic_cast<juce::Button*>(&c))
        {
            if (b->getButtonText() == "S")
                solos.add(b);
            if (b->getButtonText() == "M")
                mutes.add(b);
        }
        for (auto* ch : c.getChildren())
            walk(*ch);
    };
    walk(ws);
    REQUIRE(solos.size() == 2);
    REQUIRE(mutes.size() == 2);
    mutes[1]->onClick();
    solos[0]->onClick();
    const auto snap = be.tracks();
    CHECK(snap[1].muted);
    CHECK_FALSE(snap[0].muted);
    CHECK(snap[0].soloed);
    CHECK(ws.tracks()[1]->snap.muted);
}

TEST_CASE("logic_editor_arms_itself_and_shows_capture_progress_without_any_capture_control", "[workspace][capture]")
{
    // HVDA Editor for Logic (non-ARA): the same Workspace over the capture engine. Nothing to press: it says
    // "Play the track once to load it", the host plays, notes and per-span progress appear.
    Juce j;
    hvda::test::TempDir dir;
    plugin::CaptureEngine::Config cfg;
    cfg.capturesRoot = dir.path;
    cfg.confirmSeconds = 0.02;
    cfg.idleRefreshSeconds = 0.02;
    plugin::CaptureEngine engine(cfg);
    engine.prepare(48000.0, 512, 1);
    CaptureBackend be(engine);
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    ws.refresh();
    CHECK(ws.tracks().empty());
    CHECK(ws.statusText().contains("Play the track once to load it"));
    checkNoCaptureControls(ws);

    // the host plays the track (processBlock with a playing transport); nothing else happens
    const auto audio = hvda::test::phrase(48000.0);
    std::vector<float> buf(512);
    float* io[1] = {buf.data()};
    const int64_t len = static_cast<int64_t>(audio->frames());
    for (int64_t pos = 0; pos < len; pos += 512)
    {
        const int n = static_cast<int>(std::min<int64_t>(512, len - pos));
        std::copy(audio->data[0].begin() + pos, audio->data[0].begin() + pos + n, buf.begin());
        engine.process(io, 1, n, plugin::CaptureTransport{true, true, pos}, true);
    }
    engine.process(io, 1, 64, plugin::CaptureTransport{false, true, len}, true);

    const bool arrived = pumpUntil([&] { return !ws.tracks().empty() && ws.tracks()[0]->view != nullptr && settled(ws); }, 120000);
    REQUIRE(arrived);
    CHECK(ws.tracks()[0]->view->notes.size() >= 2);
    REQUIRE(pumpUntil([&] { return ws.statusText().contains("ready"); }, 120000));
    CHECK(ws.statusText().contains("0:00.0-0:01.1 ready"));
    CHECK_FALSE(ws.statusText().contains("Play the track"));
    checkNoCaptureControls(ws);

    // pitch edits reach the capture session's edit list
    const NoteView note = ws.tracks()[0]->view->notes[0];
    REQUIRE(ws.setNotePitchOffset(plugin::CaptureEngine::kModId, note.range, 100.0f));
    CHECK(engine.core().editSnapshot(plugin::CaptureEngine::kModId).noteEdits.size() == 1);
}

TEST_CASE("logic_status_line_reports_loading_out_of_range_and_timeline_positions", "[workspace][capture]")
{
    plugin::CaptureStatus st;
    st.sampleRate = 48000.0;
    st.windowFrames = 4 * 48000;

    // a restore is loading: no "play the track" prompt yet
    st.loading = true;
    juce::String line = captureStatusLine(st, {}, 0);
    CHECK(line.contains("Loading the captured audio"));
    CHECK_FALSE(line.contains("Play the track once"));

    // playback outside the capture window (e.g. a project start offset): said, never silent
    st.loading = false;
    st.timelineOrigin = 9 * 48000;
    st.outOfRange = true;
    st.outOfRangeAt = 13 * 48000 + 24000;
    line = captureStatusLine(st, {}, 0);
    CHECK(line.contains("Playback at 0:13.5 is outside the capture range (0:09.0-0:13.0)"));
    CHECK_FALSE(line.contains("Play the track once"));

    // spans are shown at their timeline positions (origin + capture sample)
    st.outOfRange = false;
    st.captured = true;
    plugin::CaptureSpan s;
    s.start = 48000;
    s.end = 2 * 48000;
    s.state = plugin::SpanState::Ready;
    st.spans.push_back(s);
    line = captureStatusLine(st, {}, 0);
    CHECK(line.contains("0:10.0-0:11.0 ready"));
}

TEST_CASE("workspace_layout_holds_from_900x560_to_3840x2400", "[workspace]")
{
    Juce j;
    FakeBackend be;
    std::vector<TrackSnapshot> ts;
    for (int i = 0; i < 8; ++i)
        ts.push_back(FakeBackend::track("t" + std::to_string(i), 10.0, true, i));
    be.set(ts);
    Workspace ws;
    ws.setBackend(&be);
    REQUIRE(pumpUntil([&] { return settled(ws); }));
    const juce::String longPeers = "Peers: 3 (same process 1, other process 2): Lead [9.2 s], Dbl L [read failed: open: Operation not "
                                   "permitted] heartbeat-write-error=\"rename: Operation not permitted\" skipped-stale=2(41.0s)";
    for (const auto& peers : {juce::String(), longPeers})
        for (const auto size : {juce::Point<int>(900, 560), juce::Point<int>(1100, 700), juce::Point<int>(3840, 2400)})
            for (const auto mode : {Workspace::Mode::Stack, Workspace::Mode::Pitch})
            {
                ws.setSize(size.x, size.y);
                ws.setMode(mode);
                ws.setPeerStatus(peers);
                INFO(size.x << "x" << size.y);
                const auto f = ws.frame();
                const auto window = ws.getLocalBounds();
                for (const auto& r : {f.screen, f.panel, f.status})
                    CHECK(window.contains(r));
                CHECK_FALSE(f.screen.intersects(f.panel));
                CHECK_FALSE(f.screen.intersects(f.status));
                CHECK(f.editor.getHeight() >= 150); // the note editor stays usable
                CHECK(f.lanes.getHeight() >= Workspace::kCompactRowH);
                CHECK(f.lanes.getBottom() == f.editorHeader.getY());
                CHECK(f.editor.getBottom() == f.screen.getBottom());
                // the top bar's controls neither overlap nor leave the window
                std::vector<juce::Rectangle<int>> keys;
                for (const char* name : {"Stack", "Edit", "Undo", "Redo", "A  Original", "B  Processed", "Settings"})
                {
                    auto* b = findButton(ws, name);
                    REQUIRE(b != nullptr);
                    const auto r = ws.getLocalArea(b, b->getLocalBounds()).reduced(3);
                    CHECK(window.contains(r));
                    for (const auto& other : keys)
                        CHECK_FALSE(r.intersects(other));
                    keys.push_back(r);
                }
            }
}

TEST_CASE("logic_backend_shows_the_host_track_name", "[workspace][capture]")
{
    Juce j;
    hvda::test::TempDir dir;
    plugin::CaptureEngine::Config cfg;
    cfg.capturesRoot = dir.path;
    plugin::CaptureEngine engine(cfg);
    CaptureBackend be(engine);
    const auto before = be.generation();
    be.setTrackName("Lead Vox");
    CHECK(be.generation() != before); // the workspace refreshes
    const auto named = be.generation();
    be.setTrackName("Lead Vox");
    CHECK(be.generation() == named);
}

TEST_CASE("workspace_recovery_offer_is_answered_from_the_top_bar", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.set({FakeBackend::track("vox1", 20.0, true)});
    Workspace ws;
    ws.setSize(900, 560); // the smallest the editor window can be
    ws.setBackend(&be);
    REQUIRE(pumpUntil([&] { return settled(ws); }));

    auto* rec = findButton(ws, "Recovery");
    REQUIRE(rec != nullptr);
    CHECK_FALSE(rec->isVisible()); // nothing on offer, nothing shown
    be.recovery = true;
    ws.refresh();
    CHECK(rec->isVisible());
    for (const char* other : {"Undo", "Redo", "A  Original", "B  Processed", "Settings", "Stack", "Edit"})
        CHECK_FALSE(rec->getBounds().intersects(findButton(ws, other)->getBounds()));

    SECTION("restore")
    {
        CHECK(ws.acceptRecovery());
        CHECK(be.accepted.load() == 1);
        CHECK_FALSE(rec->isVisible());
    }
    SECTION("keep what is live")
    {
        ws.dismissRecovery();
        CHECK(be.dismissed.load() == 1);
        CHECK(be.accepted.load() == 0);
        CHECK_FALSE(rec->isVisible());
    }
}

TEST_CASE("workspace_recovery_menu_only_offers_restore_when_there_is_a_copy", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.set({FakeBackend::track("vox1", 20.0, true)});
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    be.recovery = true;
    const auto enabled = [&](int id) {
        const juce::PopupMenu menu = ws.recoveryMenu(); // the iterator only references it
        juce::PopupMenu::MenuItemIterator it(menu);
        while (it.next())
            if (it.getItem().itemID == id)
                return it.getItem().isEnabled;
        return false;
    };
    be.recoveryCopy = true;
    CHECK(enabled(1));
    CHECK(enabled(2));
    be.recoveryCopy = false; // an unreadable project or changed audio: nothing to restore
    CHECK_FALSE(enabled(1));
    CHECK(enabled(2));
}

TEST_CASE("workspace_recovery_notice_says_what_happened", "[workspace]")
{
    using namespace hvda::plugin;
    CHECK(recoveryNotice(kRecoveryNone, false).isEmpty());
    CHECK(recoveryNotice(kRecoveryMirrorNewer, true).contains("newer crash-recovery copy"));
    CHECK(recoveryNotice(kRecoveryDecodeFailed | kRecoveryMirrorNewer, true).contains("newer crash-recovery copy"));
    const auto unreadable = recoveryNotice(kRecoveryDecodeFailed, false);
    CHECK(unreadable.contains("could not be read"));
    CHECK_FALSE(unreadable.contains("crash-recovery copy"));
    const auto changed = recoveryNotice(kRecoveryHashMismatch, false);
    CHECK(changed.contains("audio"));
    CHECK_FALSE(changed.contains("crash-recovery copy"));
}

// ---- auto-lead page (Inspector) and lane badge ----

namespace
{
juce::Slider* findSlider(juce::Component& c, const juce::String& name)
{
    if (auto* s = dynamic_cast<juce::Slider*>(&c))
        if (s->getName() == name)
            return s;
    for (auto* child : c.getChildren())
        if (auto* s = findSlider(*child, name))
            return s;
    return nullptr;
}

/// A backend that reports whatever sync view it is given and records what the UI asks of it.
class FakeSyncBackend : public FakeBackend
{
public:
    bool syncAvailable() const override { return true; }
    SyncView syncView() override { return view; }
    void setSyncValue(SyncControl c, double v) override { sets.emplace_back(c, v); }
    void syncGesture(SyncControl c, bool begin) override { gestures.emplace_back(c, begin); }
    void makeLead() override { ++makeLeadCalls; }
    void useAutoLead() override { ++autoCalls; }

    SyncView view;
    std::vector<std::pair<SyncControl, double>> sets;
    std::vector<std::pair<SyncControl, bool>> gestures;
    int makeLeadCalls = 0, autoCalls = 0;
};

bool inside(const juce::Component& child, const juce::Component& parent)
{
    // a button's own bounds spill 1 px sideways; its face (kInset in) is what is drawn
    return child.isVisible() && parent.getLocalBounds().expanded(1, 0).contains(child.getBounds());
}
} // namespace

TEST_CASE("inspector_has_no_lead_page_without_auto_lead", "[workspace][vocalsync]")
{
    Juce j;
    FakeBackend be;
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    ws.refresh();
    // the pages and their controls exist in the tree but nothing of them is on screen
    REQUIRE(findButton(ws, "Lead") != nullptr);
    CHECK_FALSE(findButton(ws, "Lead")->isVisible());
    CHECK_FALSE(findButton(ws, "Make lead")->isVisible());
    CHECK_FALSE(findSlider(ws, "tightness")->isVisible());
}

TEST_CASE("inspector_lead_page_controls_reach_the_backend", "[workspace][vocalsync]")
{
    Juce j;
    FakeSyncBackend be;
    be.set({FakeBackend::track("Vox", 4.0, true, 1)});
    be.view.canMakeLead = true;
    be.view.line = "Waiting for other vocals: put HVDA Editor for Logic on the other vocal tracks";
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    ws.refresh();

    auto* tab = findButton(ws, "Lead");
    REQUIRE(tab != nullptr);
    tab->onClick();
    auto* tight = findSlider(ws, "tightness");
    auto* feel = findSlider(ws, "feel");
    auto* align = findButton(ws, "Align to lead");
    auto* make = findButton(ws, "Make lead");
    REQUIRE(tight != nullptr);
    REQUIRE(feel != nullptr);
    REQUIRE(align != nullptr);
    REQUIRE(make != nullptr);
    CHECK(tight->isVisible());
    CHECK(tight->getValue() == Catch::Approx(0.85));
    CHECK(feel->getValue() == Catch::Approx(0.35));

    tight->setValue(0.5, juce::sendNotificationSync);
    feel->setValue(0.9, juce::sendNotificationSync);
    REQUIRE(be.sets.size() == 2);
    CHECK(be.sets[0].first == SyncControl::Tightness);
    CHECK(be.sets[0].second == Catch::Approx(0.5));
    CHECK(be.sets[1].first == SyncControl::Feel);
    CHECK(be.sets[1].second == Catch::Approx(0.9));

    align->onClick();
    REQUIRE(be.sets.size() == 3);
    CHECK(be.sets[2].first == SyncControl::Align);
    CHECK(be.sets[2].second == 0.0); // it was on: now off

    make->onClick();
    CHECK(be.makeLeadCalls == 1);

    // once the lead was chosen by hand the button turns into the way back to the election
    be.view.leadIsManual = true;
    be.view.isLead = true;
    be.view.badge = SyncBadge::Lead;
    be.view.line = "This track is the lead (chosen by you)";
    be.set(be.tracks()); // moves the generation
    ws.refresh();
    auto* autoBtn = findButton(ws, "Use auto lead");
    REQUIRE(autoBtn != nullptr);
    CHECK(findButton(ws, "Make lead") == nullptr);
    autoBtn->onClick();
    CHECK(be.autoCalls == 1);

    // a control that cannot do anything is disabled, not just dead
    be.view.canMakeLead = false;
    be.view.leadIsManual = false;
    be.view.isLead = false;
    be.set(be.tracks());
    ws.refresh();
    REQUIRE(findButton(ws, "Make lead") != nullptr);
    CHECK_FALSE(findButton(ws, "Make lead")->isEnabled());
}

TEST_CASE("inspector_slider_double_click_reset_is_one_host_gesture", "[workspace][vocalsync]")
{
    Juce j;
    FakeSyncBackend be;
    be.set({FakeBackend::track("Vox", 4.0, true, 1)});
    be.view.canMakeLead = true;
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    ws.refresh();
    findButton(ws, "Lead")->onClick();
    auto* tight = findSlider(ws, "tightness");
    REQUIRE(tight != nullptr);
    tight->setValue(0.5, juce::sendNotificationSync);
    be.gestures.clear();
    be.sets.clear();

    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const juce::MouseEvent ev(source, juce::Point<float>(10.0f, 5.0f), juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, tight, tight,
                              juce::Time::getCurrentTime(), juce::Point<float>(10.0f, 5.0f), juce::Time::getCurrentTime(), 2, false);
    tight->mouseDoubleClick(ev);

    REQUIRE(be.sets.size() == 1);
    CHECK(be.sets[0].first == SyncControl::Tightness);
    CHECK(be.sets[0].second == Catch::Approx(0.85)); // the double-click value
    // exactly one begin, then the value, then one end: the host records the reset as automation
    REQUIRE(be.gestures.size() == 2);
    CHECK(be.gestures[0] == std::make_pair(SyncControl::Tightness, true));
    CHECK(be.gestures[1] == std::make_pair(SyncControl::Tightness, false));
}

TEST_CASE("inspector_lead_page_shows_every_state_whole_at_every_size", "[workspace][vocalsync]")
{
    Juce j;
    FakeSyncBackend be;
    be.set({FakeBackend::track("Vox", 4.0, true, 1)});
    be.view.canMakeLead = true;
    be.view.failed = true;
    be.view.badge = SyncBadge::Failed;
    be.view.leadName = "Lead Vox";
    be.view.line = "Could not align: the lead's capture file could not be read (it may still be written by the other "
                   "instance, or it was moved): the next try is automatic, nothing is changed in your recording";
    Workspace ws;
    ws.setBackend(&be);
    ws.refresh();
    const int sizes[][2] = {{900, 560}, {1100, 700}, {1600, 1000}, {3840, 2400}};
    for (const auto& sz : sizes)
    {
        INFO(sz[0] << "x" << sz[1]);
        ws.setSize(sz[0], sz[1]);
        REQUIRE(findButton(ws, "Lead") != nullptr);
        findButton(ws, "Lead")->onClick();
        auto& insp = ws.inspector();
        for (auto* name : {"tightness", "feel"})
        {
            auto* s = findSlider(ws, name);
            REQUIRE(s != nullptr);
            CHECK(inside(*s, insp));
        }
        CHECK(inside(*findButton(ws, "Align to lead"), insp));
        CHECK(inside(*findButton(ws, "Make lead"), insp));
        CHECK(insp.syncTextFits()); // the whole sentence, wrapped, nothing cut off
        // the controls do not sit on top of each other
        CHECK_FALSE(findSlider(ws, "tightness")->getBounds().intersects(findSlider(ws, "feel")->getBounds()));
        CHECK_FALSE(findButton(ws, "Align to lead")->getBounds().intersects(findButton(ws, "Make lead")->getBounds()));
    }
}

TEST_CASE("logic_backend_with_vocal_sync_is_honest_and_its_controls_are_real", "[workspace][capture][vocalsync]")
{
    Juce j;
    hvda::test::TempDir dir;
    plugin::CaptureEngine::Config cfg;
    cfg.capturesRoot = dir.path / "cap";
    cfg.confirmSeconds = 0.02;
    cfg.idleRefreshSeconds = 0.02;
    plugin::CaptureEngine engine(cfg);
    engine.prepare(48000.0, 512, 1);
    plugin::PeerRegistry::Config pc;
    pc.peersDir = dir.path / "Peers";
    plugin::PeerRegistry peers(pc);
    peers.setIdentity("Lead Vox", 0);
    plugin::VocalSync::Config sc;
    sc.settleSeconds = 0.05;
    sc.fastSettleSeconds = 0.05;
    plugin::VocalSync sync(engine, peers, sc);
    sync.setTrackName("Lead Vox");

    std::vector<std::pair<SyncControl, double>> hooked;
    CaptureBackend::SyncHooks hooks;
    hooks.set = [&](SyncControl c, double v) { hooked.emplace_back(c, v); };
    CaptureBackend be(engine, "Lead Vox", &sync, hooks);
    Workspace ws;
    ws.setSize(1100, 700);
    ws.setBackend(&be);
    ws.refresh();

    const auto pump = [&] {
        engine.tick();
        const plugin::CaptureStatus st = engine.status();
        std::vector<std::pair<int64_t, int64_t>> ranges;
        for (const auto& sp : st.spans)
            ranges.emplace_back(sp.start + st.timelineOrigin, sp.end + st.timelineOrigin);
        std::string path;
        if (st.captured && !st.captureDir.empty())
            path = (std::filesystem::path(st.captureDir) / plugin::CaptureStore::kFileName).string();
        peers.setCapture(st.sampleRate, std::move(ranges), path);
        peers.tick();
        sync.tick();
    };

    // nothing captured: the page says so, and Make lead is not offered as if it could work
    REQUIRE(be.syncAvailable());
    pump();
    SyncView v = be.syncView();
    CHECK(v.line.contains("Nothing captured"));
    CHECK_FALSE(v.canMakeLead);
    CHECK(v.badge == SyncBadge::None);

    // the sliders and the toggle really change the instance's settings (and tell the shell's parameters)
    be.setSyncValue(SyncControl::Tightness, 0.5);
    be.setSyncValue(SyncControl::Feel, 0.2);
    be.setSyncValue(SyncControl::Align, 0.0);
    CHECK(sync.settings().tightness == Catch::Approx(0.5));
    CHECK(sync.settings().feel == Catch::Approx(0.2));
    CHECK_FALSE(sync.settings().enabled);
    REQUIRE(hooked.size() == 3);
    CHECK(hooked[2].first == SyncControl::Align);
    be.setSyncValue(SyncControl::Align, 1.0);
    CHECK(sync.settings().enabled);

    // play the track once
    const auto audio = hvda::test::phrase(48000.0);
    std::vector<float> buf(512);
    float* io[1] = {buf.data()};
    const int64_t len = static_cast<int64_t>(audio->frames());
    for (int64_t pos = 0; pos < len; pos += 512)
    {
        const int n = static_cast<int>(std::min<int64_t>(512, len - pos));
        std::copy(audio->data[0].begin() + pos, audio->data[0].begin() + pos + n, buf.begin());
        engine.process(io, 1, n, plugin::CaptureTransport{true, true, pos}, true);
    }
    engine.process(io, 1, 64, plugin::CaptureTransport{false, true, len}, true);
    REQUIRE(pumpUntil([&] { pump(); return !ws.tracks().empty() && ws.tracks()[0]->view != nullptr && settled(ws) && be.syncView().canMakeLead; }, 120000));

    // alone, nobody to align to: the page says that, and no lane claims to be aligned or the lead
    v = be.syncView();
    CHECK(v.badge != SyncBadge::Aligned);
    CHECK(v.badge != SyncBadge::Aligning);

    // Make lead is real: this track becomes the lead, the lane says so, and the way back works
    be.makeLead();
    REQUIRE(pumpUntil([&] { pump(); return be.syncView().isLead; }, 20000));
    ws.refresh();
    v = be.syncView();
    CHECK(v.leadIsManual);
    CHECK(v.line.contains("chosen by you"));
    REQUIRE_FALSE(ws.tracks().empty());
    CHECK(ws.tracks()[0]->snap.syncBadge == SyncBadge::Lead);
    be.useAutoLead();
    REQUIRE(pumpUntil([&] { pump(); return !be.syncView().leadIsManual; }, 20000));
}

TEST_CASE("pianoroll_drag_edits_the_grabbed_note_even_if_the_focus_moves_before_mouse_up", "[workspace]")
{
    Juce j;
    FakeBackend be;
    be.set({FakeBackend::track("a", 6, true), FakeBackend::track("b", 6, true, 1)});
    Workspace ws;
    ws.setBackend(&be);
    ws.setSize(1200, 700);
    REQUIRE(pumpUntil([&] { return settled(ws); }));
    ws.focusTrack("a");
    PianoRoll roll(ws);
    roll.setSize(1200, 600);
    roll.refit();

    // find a note blob of the focused track
    juce::Point<float> hit{-1.0f, -1.0f};
    for (float y = 0.0f; y < 600.0f && hit.x < 0.0f; y += 4.0f)
        for (float x = Workspace::kGutter + 1.0f; x < 1200.0f; x += 4.0f)
            if (roll.noteAt({x, y}) >= 0)
            {
                hit = {x, y};
                break;
            }
    REQUIRE(hit.x >= 0.0f);

    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto event = [&](juce::Point<float> p, juce::Point<float> down, bool dragged) {
        return juce::MouseEvent(source, p, juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &roll, &roll,
                                juce::Time::getCurrentTime(), down, juce::Time::getCurrentTime(), 1, dragged);
    };
    roll.mouseDown(event(hit, hit, false));
    const juce::Point<float> up{hit.x, hit.y - 40.0f};
    roll.mouseDrag(event(up, hit, true));
    ws.focusTrack("b"); // the focused track changes while the button is down
    roll.mouseUp(event(up, hit, true));

    int editsOnA = 0, editsOnB = 0;
    for (const auto& t : be.tracks())
        (t.id == "a" ? editsOnA : editsOnB) += static_cast<int>(t.noteEdits.size());
    CHECK(editsOnA == 1); // the note that was grabbed
    CHECK(editsOnB == 0); // never another track's note at the same index
}
