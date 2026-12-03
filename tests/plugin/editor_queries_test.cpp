#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

#include <hvda/plugin/MixSession.h>

#include <algorithm>
#include <chrono>
#include <thread>

// What the editor workspace reads from ControllerCore (Task 15): the generation counter that analysis
// workers bump, the immutable analysis, the edit snapshot, the processed-audio read and per-track
// mute / solo in the playback path.

using namespace hvda;
using namespace hvda::plugin;
using namespace hvda::test;
using namespace std::chrono_literals;

namespace
{
constexpr auto kWait = 120000ms;

struct OneRegion : RegionSource
{
    std::vector<BlockRegion> regions;
    void collect(std::vector<BlockRegion>& out) override { out.insert(out.end(), regions.begin(), regions.end()); }
};

struct NoLock : ProcessingLock
{
    bool tryEnterRead() noexcept override { return true; }
    void enterRead() noexcept override {}
    void exitRead() noexcept override {}
};
} // namespace

TEST_CASE("editor_queries: analysis results arrive through the generation counter and analysisFor", "[plugin][editor]")
{
    auto audio = phrase(48000.0);
    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    core.modificationCreated("mod", "src", std::nullopt);
    CHECK(core.analysisFor("mod") == nullptr);
    CHECK(core.analysisFor("nope") == nullptr);
    const uint64_t g0 = core.uiGeneration();
    core.sampleAccessChanged("src", true, std::make_shared<FakeReader>(audio));
    REQUIRE(core.waitForAnalysisIdle(kWait));
    CHECK(core.uiGeneration() > g0); // bumped from the analysis workers
    const auto a = core.analysisFor("mod");
    REQUIRE(a != nullptr);
    CHECK_FALSE(a->notes.empty());
    CHECK(a->notes.size() == core.notesFor("mod").size());
    CHECK(a->audio != nullptr);
    CHECK_FALSE(a->track.frames.empty());
}

TEST_CASE("editor_queries: editSnapshot follows edit, undo and redo", "[plugin][editor]")
{
    auto audio = phrase(48000.0);
    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    core.modificationCreated("mod", "src", std::nullopt);
    core.sampleAccessChanged("src", true, std::make_shared<FakeReader>(audio));
    REQUIRE(core.waitForAnalysisIdle(kWait));
    const auto notes = core.notesFor("mod");
    REQUIRE_FALSE(notes.empty());

    auto s0 = core.editSnapshot("mod");
    CHECK(s0.noteEdits.empty());
    CHECK_FALSE(s0.canUndo);
    CHECK_FALSE(s0.canRedo);

    const uint64_t g = core.uiGeneration();
    core.applyEdit("mod", setNote(notes[0].range, 150.0f));
    CHECK(core.uiGeneration() > g);
    auto s1 = core.editSnapshot("mod");
    REQUIRE(s1.noteEdits.size() == 1);
    CHECK(s1.noteEdits[0].anchor == notes[0].range);
    CHECK(s1.noteEdits[0].pitchCents == 150.0f);
    CHECK(s1.canUndo);
    CHECK_FALSE(s1.canRedo);
    CHECK(s1.revision > s0.revision);

    core.undo("mod");
    auto s2 = core.editSnapshot("mod");
    CHECK(s2.noteEdits.empty());
    CHECK_FALSE(s2.canUndo);
    CHECK(s2.canRedo);
    core.redo("mod");
    CHECK(core.editSnapshot("mod").noteEdits.size() == 1);
    CHECK(core.editSnapshot("unknown").noteEdits.empty());
}

TEST_CASE("editor_queries: readOutputMono serves the last good render and renderPending says when it changes", "[plugin][editor]")
{
    auto audio = phrase(48000.0);
    ControllerCore::Config cfg;
    cfg.renderOverride = [](const RenderJobInputs& in, const RenderRegion& r, AudioBuffer& out) {
        std::this_thread::sleep_for(30ms);
        const AudioBuffer& a = *in.source->audio;
        out.sampleRate = a.sampleRate;
        out.channels = a.channels;
        out.data.assign(a.data.size(), {});
        for (size_t c = 0; c < a.data.size(); ++c)
        {
            out.data[c].assign(a.data[c].begin() + r.start, a.data[c].begin() + r.end);
            for (auto& v : out.data[c])
                v *= 0.5f; // the "processing"
        }
    };
    ControllerCore core(cfg);
    core.sourceCreated(descFor("src", *audio));
    core.modificationCreated("mod", "src", std::nullopt);
    std::vector<float> buf(2048, 9.0f);
    CHECK_FALSE(core.readOutputMono("mod", 0, 16, buf.data())); // no audio yet
    core.sampleAccessChanged("src", true, std::make_shared<FakeReader>(audio));
    REQUIRE(core.waitForAnalysisIdle(kWait));

    // unedited: the output is the original
    REQUIRE(core.readOutputMono("mod", 8000, 2048, buf.data()));
    for (int i = 0; i < 2048; ++i)
        REQUIRE(buf[static_cast<size_t>(i)] == audio->data[0][static_cast<size_t>(8000 + i)]);

    const auto notes = core.notesFor("mod");
    REQUIRE_FALSE(notes.empty());
    core.applyEdit("mod", setNote(notes[0].range, 100.0f));
    CHECK(core.renderPending("mod")); // renders take >= 30 ms
    const auto deadline = std::chrono::steady_clock::now() + kWait;
    while (core.renderPending("mod") && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    REQUIRE_FALSE(core.renderPending("mod"));
    const int64_t mid = (notes[0].range.start + notes[0].range.end) / 2;
    REQUIRE(core.readOutputMono("mod", mid, 64, buf.data()));
    for (int i = 0; i < 64; ++i)
        CHECK(buf[static_cast<size_t>(i)] == 0.5f * audio->data[0][static_cast<size_t>(mid + i)]);
    CHECK_FALSE(core.renderPending("nope"));
}

namespace
{
/// Two takes, a region each over the whole phrase; renders one block through PlaybackBlockProcessor.
struct MixRig
{
    double sr = 48000.0;
    std::shared_ptr<const AudioBuffer> a = phrase(48000.0, 220.0, 330.0), b = phrase(48000.0, 180.0, 260.0);
    ControllerCore core{{}};
    OneRegion regions;
    PlaybackBlockProcessor proc;
    NoLock lock;
    static constexpr int n = 2048;
    static constexpr int64_t at = 9000;
    std::vector<float> out = std::vector<float>(n);

    MixRig()
    {
        core.sourceCreated(descFor("sa", *a));
        core.sourceCreated(descFor("sb", *b));
        auto ma = core.modificationCreated("ma", "sa", std::nullopt);
        auto mb = core.modificationCreated("mb", "sb", std::nullopt);
        core.sampleAccessChanged("sa", true, std::make_shared<FakeReader>(a));
        core.sampleAccessChanged("sb", true, std::make_shared<FakeReader>(b));
        REQUIRE(core.waitForAnalysisIdle(kWait));
        for (auto& m : {ma, mb})
        {
            BlockRegion r;
            r.mod = m;
            r.timing = RegionTiming{sr, 0, static_cast<int64_t>(a->frames()), 0.0};
            r.sourceRate = sr;
            regions.regions.push_back(r);
        }
        proc.prepare(n, 1);
    }
    void render(bool realtime = true)
    {
        float* p = out.data();
        REQUIRE(proc.process(core, lock, regions, realtime, at, n, &p, 1, kWait) == PlaybackBlockProcessor::Result::Rendered);
    }
    /// out == wa * a + wb * b over the block?
    bool matches(float wa, float wb) const
    {
        for (int i = 0; i < n; ++i)
            if (out[static_cast<size_t>(i)] != wa * a->data[0][static_cast<size_t>(at + i)] + wb * b->data[0][static_cast<size_t>(at + i)])
                return false;
        return true;
    }
};
} // namespace

TEST_CASE("editor_queries: mute and solo gate the playback path per track", "[plugin][editor]")
{
    MixRig r;
    MixSession ed(r.core);
    ed.setScope({"ma", "mb"});
    r.render();
    CHECK(r.matches(1.0f, 1.0f));

    r.core.setTrackMute("mb", true);
    CHECK(r.core.trackMuted("mb"));
    r.render();
    CHECK(r.matches(1.0f, 0.0f));

    r.core.setTrackMute("mb", false);
    ed.setSoloed("mb", true);
    CHECK(r.core.trackSoloed("mb"));
    r.render();
    CHECK(r.matches(0.0f, 1.0f));

    ed.setSoloed("ma", true); // two soloed
    r.render();
    CHECK(r.matches(1.0f, 1.0f));
    r.core.setTrackMute("ma", true); // mute beats solo
    r.render();
    CHECK(r.matches(0.0f, 1.0f));

    r.core.setTrackMute("ma", false);
    ed.setSoloed("ma", false);
    ed.setSoloed("mb", false);
    r.render();
    CHECK(r.matches(1.0f, 1.0f));
}

TEST_CASE("editor_mix_solo_is_scoped_to_the_editor_that_set_it", "[plugin][editor]")
{
    MixRig r;
    {
        MixSession editorA(r.core), editorB(r.core);
        editorA.setScope({"ma"}); // editor A shows only take a, editor B only take b
        editorB.setScope({"mb"});
        editorA.setSoloed("ma", true);
        r.render();
        CHECK(r.matches(1.0f, 1.0f)); // a solo in A does not silence B's track
        CHECK(r.core.trackSoloed("ma"));

        editorB.setMuted("mb", true); // B's own mute still works
        r.render();
        CHECK(r.matches(1.0f, 0.0f));

        // within one editor a solo does silence its other tracks
        editorB.setMuted("mb", false);
        editorA.setScope({"ma", "mb"});
        editorA.setSoloed("ma", true);
        r.render();
        CHECK(r.matches(1.0f, 0.0f));
    }
}

TEST_CASE("editor_mix_closing_an_editor_clears_its_mute_and_solo", "[plugin][editor]")
{
    MixRig r;
    {
        MixSession keep(r.core);
        keep.setScope({"mb"});
        keep.setMuted("mb", true);
        {
            MixSession closing(r.core);
            closing.setScope({"ma", "mb"});
            closing.setMuted("ma", true);
            closing.setSoloed("ma", true);
            r.render();
            CHECK(r.matches(0.0f, 0.0f)); // ma muted (mute beats solo), mb muted and silenced
        } // editor closes
        CHECK_FALSE(r.core.trackMuted("ma"));
        CHECK_FALSE(r.core.trackSoloed("ma"));
        r.render();
        CHECK(r.matches(1.0f, 0.0f)); // ma audible again; mb is still muted by the editor that is open
        keep.setMuted("mb", false);
        r.render();
        CHECK(r.matches(1.0f, 1.0f)); // and mb is not left silenced by the closed editor's solo
    }
    r.render();
    CHECK(r.matches(1.0f, 1.0f));
}

TEST_CASE("editor_mix_closing_the_soloing_editor_releases_the_tracks_it_silenced", "[plugin][editor]")
{
    MixRig r;
    {
        MixSession a(r.core);
        a.setScope({"ma", "mb"});
        a.setSoloed("ma", true); // silences mb; mb is not touched by this editor's own mute / solo
        r.render();
        CHECK(r.matches(1.0f, 0.0f));
    }
    r.render();
    CHECK(r.matches(1.0f, 1.0f));
}

TEST_CASE("editor_mix_a_track_removed_from_scope_is_released", "[plugin][editor]")
{
    MixRig r;
    MixSession a(r.core);
    a.setScope({"ma", "mb"});
    a.setSoloed("ma", true);
    r.render();
    CHECK(r.matches(1.0f, 0.0f));
    a.setScope({"ma"}); // mb is no longer shown by this editor
    r.render();
    CHECK(r.matches(1.0f, 1.0f));
}

TEST_CASE("editor_mix_overlapping_scopes_keep_what_another_solo_still_silences", "[plugin][editor]")
{
    MixRig r;
    // a third take so that the two editors can overlap on mb
    auto c = phrase(48000.0, 150.0, 240.0);
    r.core.sourceCreated(descFor("sc", *c));
    auto mc = r.core.modificationCreated("mc", "sc", std::nullopt);
    r.core.sampleAccessChanged("sc", true, std::make_shared<FakeReader>(c));
    REQUIRE(r.core.waitForAnalysisIdle(kWait));
    BlockRegion rc;
    rc.mod = mc;
    rc.timing = RegionTiming{r.sr, 0, static_cast<int64_t>(c->frames()), 0.0};
    rc.sourceRate = r.sr;
    r.regions.regions.push_back(rc);
    const auto audible = [&](size_t i) { return r.regions.regions[i].mod->audible(); };
    {
        MixSession a(r.core);
        a.setScope({"ma", "mb"});
        {
            MixSession b(r.core);
            b.setScope({"mb", "mc"});
            a.setSoloed("ma", true); // silences mb (in A's scope)
            b.setSoloed("mc", true); // silences mb too (in B's scope)
            CHECK(audible(0));
            CHECK_FALSE(audible(1));
            CHECK(audible(2));
        } // B closes: its solo goes, but A's solo still silences mb
        CHECK_FALSE(r.core.trackSoloed("mc"));
        CHECK(r.core.trackSoloed("ma"));
        CHECK(audible(0));
        CHECK_FALSE(audible(1));
        CHECK(audible(2));
    }
    CHECK(audible(0));
    CHECK(audible(1));
    CHECK(audible(2));
}

TEST_CASE("playback_offline_bounce_ignores_audition_and_mute_solo", "[plugin][editor]")
{
    MixRig r;
    // an edit so that "processed" differs from "original"
    r.core.applyEdit("ma", setNote(r.core.notesFor("ma")[0].range, 100.0f));
    REQUIRE(r.core.waitForRender(*r.regions.regions[0].mod, 0, static_cast<int64_t>(r.a->frames()), kWait));
    r.core.setAuditionOriginal(true);
    MixSession ed(r.core);
    ed.setScope({"ma", "mb"});
    ed.setSoloed("mb", true);
    ed.setMuted("ma", true);

    r.render(true);
    CHECK(r.matches(0.0f, 1.0f)); // realtime honours the monitoring aids

    std::vector<float> realtimeOut = r.out;
    r.render(false);
    // offline: processed (not original) and every region audible, regardless of A/B, mute or solo
    CHECK(r.out != realtimeOut);
    std::vector<float> procA(MixRig::n), tmp(MixRig::n);
    REQUIRE(r.core.readOutputMono("ma", MixRig::at, MixRig::n, procA.data()));
    bool ok = true;
    bool differsFromOriginal = false;
    for (int i = 0; i < MixRig::n; ++i)
    {
        const size_t k = static_cast<size_t>(MixRig::at + i);
        ok = ok && r.out[static_cast<size_t>(i)] == procA[static_cast<size_t>(i)] + r.b->data[0][k];
        differsFromOriginal = differsFromOriginal || procA[static_cast<size_t>(i)] != r.a->data[0][k];
    }
    CHECK(ok);
    CHECK(differsFromOriginal);
    r.core.setAuditionOriginal(false);
}
