#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

using namespace hvda;
using namespace hvda::plugin;
using namespace hvda::test;
using namespace std::chrono_literals;

namespace
{
constexpr auto kWait = 120000ms;

bool bitEqual(float a, float b)
{
    return std::memcmp(&a, &b, sizeof a) == 0;
}
} // namespace

TEST_CASE("playback_renderer_null_no_edits: an unedited region is bit-identical at any offset, latency 0", "[plugin]")
{
    const double sr = 48000.0;
    auto mono = phrase(sr);
    auto audio = stereoOf(*mono);
    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    auto mod = core.modificationCreated("mod", "src", std::nullopt);
    auto reader = std::make_shared<FakeReader>(audio);
    core.sampleAccessChanged("src", true, reader);

    RegionRenderer rr;
    rr.prepare(512, 2);
    // Region placed at host sample 7777, starting 0.25 s into the source, running 0.5 s.
    RegionTiming t;
    t.hostRate = sr;
    t.playbackStart = 7777;
    t.playbackEnd = 7777 + 24000;
    t.modStartSec = 0.25;
    const int64_t srcStart = 12000;

    const auto check = [&](const char* when) {
        INFO(when);
        REQUIRE(core.waitForRender(*mod, 0, static_cast<int64_t>(audio->frames()), kWait));
        bool ok = false;
        // Render from before the region to after it, in odd-sized blocks.
        const int64_t from = 7000, n = 26000;
        const auto out = renderRegion(rr, *mod, t, from, n, 2, 333, &ok);
        REQUIRE(ok);
        int mismatches = 0;
        for (int64_t i = 0; i < n; ++i)
        {
            const int64_t h = from + i;
            for (int c = 0; c < 2; ++c)
            {
                const float got = out[static_cast<size_t>(c)][static_cast<size_t>(i)];
                const float want = (h >= t.playbackStart && h < t.playbackEnd)
                                       ? audio->data[static_cast<size_t>(c)][static_cast<size_t>(h - t.playbackStart + srcStart)]
                                       : 0.0f;
                mismatches += bitEqual(got, want) ? 0 : 1;
            }
        }
        CHECK(mismatches == 0);
    };
    check("audio loaded (analysis may still run)");
    REQUIRE(core.waitForAnalysisIdle(kWait));
    CHECK(core.isPreservingSourceSignal("mod"));
    check("after analysis");

    SECTION("an edit made and undone renders the original again")
    {
        const auto notes = core.notesFor("mod");
        REQUIRE_FALSE(notes.empty());
        core.applyEdit("mod", setNote(notes[0].range, 200.0f));
        CHECK_FALSE(core.isPreservingSourceSignal("mod"));
        core.undo("mod");
        check("after undo");
    }
    SECTION("mono source into a stereo bus feeds both channels")
    {
        ControllerCore core2({});
        core2.sourceCreated(descFor("m", *mono));
        auto mmod = core2.modificationCreated("mm", "m", std::nullopt);
        core2.sampleAccessChanged("m", true, std::make_shared<FakeReader>(mono));
        REQUIRE(core2.waitForRender(*mmod, 0, 1, kWait));
        bool ok = false;
        const auto out = renderRegion(rr, *mmod, t, t.playbackStart, 4000, 2, 512, &ok);
        REQUIRE(ok);
        for (int64_t i = 0; i < 4000; ++i)
        {
            CHECK(bitEqual(out[0][static_cast<size_t>(i)], mono->data[0][static_cast<size_t>(srcStart + i)]));
            CHECK(bitEqual(out[1][static_cast<size_t>(i)], mono->data[0][static_cast<size_t>(srcStart + i)]));
        }
    }
}

TEST_CASE("playback_renderer_offline_waits_for_pending: a bounce waits for analysis and pending renders", "[plugin]")
{
    const double sr = 48000.0;
    auto audio = phrase(sr);
    std::atomic<int> rendersDone{0};
    ControllerCore::Config cfg;
    // A slow render with a known result: half the source.
    cfg.renderOverride = [&](const RenderJobInputs& in, const RenderRegion& r, AudioBuffer& out) {
        std::this_thread::sleep_for(150ms);
        const AudioBuffer& a = *in.source->audio;
        out.sampleRate = a.sampleRate;
        out.channels = a.channels;
        out.data.assign(a.data.size(), {});
        for (size_t c = 0; c < a.data.size(); ++c)
        {
            out.data[c].assign(a.data[c].begin() + r.start, a.data[c].begin() + r.end);
            for (auto& v : out.data[c])
                v *= 0.5f;
        }
        rendersDone.fetch_add(1);
    };
    ControllerCore core(cfg);
    core.sourceCreated(descFor("src", *audio));
    auto mod = core.modificationCreated("mod", "src", std::nullopt);
    // The edit lands before the source is even loaded: the bounce must wait for load, analysis and render.
    const SampleRange edited{8000, 16000};
    core.applyEdit("mod", setNote(edited, 200.0f));
    core.sampleAccessChanged("src", true, std::make_shared<FakeReader>(audio));
    CHECK(rendersDone.load() == 0);

    RegionTiming t;
    t.hostRate = sr;
    t.playbackStart = 1000;
    t.playbackEnd = 1000 + static_cast<int64_t>(audio->frames());
    t.modStartSec = 0.0;
    RegionRenderer rr;
    rr.prepare(1024, 1);
    // Offline (isNonRealtime) path: wait for the block's source range, then read.
    const int64_t from = t.playbackStart + edited.start, n = edited.end - edited.start;
    const auto range = RegionRenderer::sourceRangeFor(t, sr, from, static_cast<int>(std::min<int64_t>(n, 1024)));
    CHECK(range.first == edited.start);
    REQUIRE(core.waitForRender(*mod, edited.start, edited.end, kWait));
    CHECK(rendersDone.load() > 0);
    bool ok = false;
    const auto out = renderRegion(rr, *mod, t, from, n, 1, 1024, &ok);
    REQUIRE(ok);
    int mismatches = 0;
    for (int64_t i = 0; i < n; ++i)
        mismatches += bitEqual(out[0][static_cast<size_t>(i)], audio->data[0][static_cast<size_t>(edited.start + i)] * 0.5f) ? 0 : 1;
    CHECK(mismatches == 0);

    SECTION("a second edit is waited for too (monotone revisions: no spurious failure)")
    {
        const int before = rendersDone.load();
        core.applyEdit("mod", setNote(edited, -100.0f));
        core.applyEdit("mod", setNote(edited, 50.0f)); // supersedes the previous job
        REQUIRE(core.waitForRender(*mod, edited.start, edited.end, kWait));
        CHECK(rendersDone.load() > before);
    }
}

TEST_CASE("playback_renderer_rate_mismatch: a 44.1 kHz source plays at the right pitch and time in a 48 kHz host",
          "[plugin]")
{
    const double srcRate = 44100.0, hostRate = 48000.0, f = 441.0;
    auto audio = std::make_shared<const AudioBuffer>(hvda::signals::sine(f, 2.0, srcRate, 0.5));
    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    auto mod = core.modificationCreated("mod", "src", std::nullopt);
    core.sampleAccessChanged("src", true, std::make_shared<FakeReader>(audio));
    REQUIRE(core.waitForRender(*mod, 0, 1, kWait));

    RegionTiming t;
    t.hostRate = hostRate;
    t.playbackStart = 4800;
    t.playbackEnd = 4800 + 48000; // 1 s of host time
    t.modStartSec = 0.25;
    RegionRenderer rr;
    rr.prepare(480, 1);
    bool ok = false;
    const int64_t from = 4000, n = 50000;
    const auto out = renderRegion(rr, *mod, t, from, n, 1, 480, &ok);
    REQUIRE(ok);
    double maxErr = 0.0;
    int outsideNonZero = 0;
    for (int64_t i = 0; i < n; ++i)
    {
        const int64_t h = from + i;
        const float got = out[0][static_cast<size_t>(i)];
        if (h < t.playbackStart || h >= t.playbackEnd)
        {
            outsideNonZero += got != 0.0f ? 1 : 0;
            continue;
        }
        const double tt = t.modStartSec + static_cast<double>(h - t.playbackStart) / hostRate; // source seconds
        const double want = 0.5 * std::sin(2.0 * M_PI * f * tt);
        maxErr = std::max(maxErr, std::abs(want - static_cast<double>(got)));
    }
    INFO("max error " << maxErr);
    CHECK(maxErr < 1e-3); // right pitch and timing (a wrong ratio or offset errs by ~1)
    CHECK(outsideNonZero == 0);

    SECTION("48 kHz source in a 44.1 kHz host")
    {
        auto hi = std::make_shared<const AudioBuffer>(hvda::signals::sine(f, 2.0, hostRate, 0.5));
        ControllerCore c2({});
        c2.sourceCreated(descFor("s", *hi));
        auto m2 = c2.modificationCreated("m", "s", std::nullopt);
        c2.sampleAccessChanged("s", true, std::make_shared<FakeReader>(hi));
        REQUIRE(c2.waitForRender(*m2, 0, 1, kWait));
        RegionTiming t2 = t;
        t2.hostRate = srcRate;
        t2.playbackEnd = t2.playbackStart + 44100;
        const auto o2 = renderRegion(rr, *m2, t2, t2.playbackStart, 44100, 1, 480, &ok);
        REQUIRE(ok);
        double e2 = 0.0;
        for (int64_t i = 0; i < 44100; ++i)
        {
            const double tt = t2.modStartSec + static_cast<double>(i) / srcRate;
            e2 = std::max(e2, std::abs(0.5 * std::sin(2.0 * M_PI * f * tt) - static_cast<double>(o2[0][static_cast<size_t>(i)])));
        }
        CHECK(e2 < 1e-3);
    }
}

TEST_CASE("playback_renderer_no_audio_is_silent: before sample access a region renders nothing", "[plugin]")
{
    auto audio = phrase(48000.0);
    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    auto mod = core.modificationCreated("mod", "src", std::nullopt);
    RegionRenderer rr;
    rr.prepare(256, 1);
    std::vector<float> out(256, 0.25f);
    float* p = out.data();
    CHECK_FALSE(rr.render(*mod, RegionTiming{48000.0, 0, 100000, 0.0}, 0, 256, &p, 1, true));
    CHECK(out[0] == 0.25f); // untouched
    // Offline wait returns at once when no sample access is pending.
    CHECK(core.waitForRender(*mod, 0, 256, 1000ms));
}
