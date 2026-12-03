#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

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

TEST_CASE("editor_queries: mute and solo gate the playback path per track", "[plugin][editor]")
{
    const double sr = 48000.0;
    auto a = phrase(sr, 220.0, 330.0);
    auto b = phrase(sr, 180.0, 260.0);
    ControllerCore core({});
    core.sourceCreated(descFor("sa", *a));
    core.sourceCreated(descFor("sb", *b));
    auto ma = core.modificationCreated("ma", "sa", std::nullopt);
    auto mb = core.modificationCreated("mb", "sb", std::nullopt);
    core.sampleAccessChanged("sa", true, std::make_shared<FakeReader>(a));
    core.sampleAccessChanged("sb", true, std::make_shared<FakeReader>(b));
    REQUIRE(core.waitForAnalysisIdle(kWait));

    OneRegion regions;
    for (auto& m : {ma, mb})
    {
        BlockRegion r;
        r.mod = m;
        r.timing = RegionTiming{sr, 0, static_cast<int64_t>(a->frames()), 0.0};
        r.sourceRate = sr;
        regions.regions.push_back(r);
    }
    PlaybackBlockProcessor proc;
    const int n = 2048;
    proc.prepare(n, 1);
    NoLock lock;
    const int64_t at = 9000;
    std::vector<float> out(static_cast<size_t>(n));
    float* p = out.data();
    const auto render = [&] {
        REQUIRE(proc.process(core, lock, regions, true, at, n, &p, 1) == PlaybackBlockProcessor::Result::Rendered);
    };
    const auto expect = [&](float wa, float wb) {
        for (int i = 0; i < n; ++i)
            REQUIRE(out[static_cast<size_t>(i)] == wa * a->data[0][static_cast<size_t>(at + i)] + wb * b->data[0][static_cast<size_t>(at + i)]);
    };

    render();
    expect(1.0f, 1.0f);
    CHECK_FALSE(core.anySolo());

    core.setTrackMute("mb", true);
    CHECK(core.trackMuted("mb"));
    render();
    expect(1.0f, 0.0f);

    core.setTrackMute("mb", false);
    core.setTrackSolo("mb", true);
    CHECK(core.anySolo());
    CHECK(core.trackSoloed("mb"));
    render();
    expect(0.0f, 1.0f);

    core.setTrackSolo("ma", true); // two soloed
    render();
    expect(1.0f, 1.0f);
    core.setTrackMute("ma", true); // mute beats solo
    render();
    expect(0.0f, 1.0f);

    core.setTrackMute("ma", false);
    core.setTrackSolo("ma", false);
    core.setTrackSolo("mb", false);
    CHECK_FALSE(core.anySolo());
    render();
    expect(1.0f, 1.0f);

    // a soloed modification that goes away must not leave the document soloed
    core.setTrackSolo("mb", true);
    core.modificationDestroyed("mb");
    CHECK_FALSE(core.anySolo());
}
