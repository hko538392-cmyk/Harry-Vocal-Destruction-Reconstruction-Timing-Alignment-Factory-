#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/Formant.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Maps.h>
#include <hvda/render/RenderCache.h>
#include <hvda/render/RenderScheduler.h>
#include <hvda/render/RenderUnits.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>
#include <vector>

// ---- allocation hook (render_read_no_alloc): counts operator new / delete made on a thread that has
// set g_countAllocs. Replaces the global operators for the whole test executable.
namespace
{
thread_local bool g_countAllocs = false;
std::atomic<long> g_allocCount{0};

void* countedAlloc(std::size_t n, std::size_t align)
{
    if (g_countAllocs)
        g_allocCount.fetch_add(1, std::memory_order_relaxed);
    if (n == 0)
        n = 1;
    void* p = nullptr;
    if (align <= alignof(std::max_align_t))
        p = std::malloc(n);
    else if (posix_memalign(&p, align, n) != 0)
        p = nullptr;
    if (!p)
        throw std::bad_alloc();
    return p;
}
void countedFree(void* p) noexcept
{
    if (g_countAllocs && p)
        g_allocCount.fetch_add(1, std::memory_order_relaxed);
    std::free(p);
}
} // namespace

// NOLINTBEGIN
void* operator new(std::size_t n) { return countedAlloc(n, 0); }
void* operator new[](std::size_t n) { return countedAlloc(n, 0); }
void* operator new(std::size_t n, std::align_val_t a) { return countedAlloc(n, static_cast<std::size_t>(a)); }
void* operator new[](std::size_t n, std::align_val_t a) { return countedAlloc(n, static_cast<std::size_t>(a)); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { try { return countedAlloc(n, 0); } catch (...) { return nullptr; } }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { try { return countedAlloc(n, 0); } catch (...) { return nullptr; } }
void operator delete(void* p) noexcept { countedFree(p); }
void operator delete[](void* p) noexcept { countedFree(p); }
void operator delete(void* p, std::size_t) noexcept { countedFree(p); }
void operator delete[](void* p, std::size_t) noexcept { countedFree(p); }
void operator delete(void* p, std::align_val_t) noexcept { countedFree(p); }
void operator delete[](void* p, std::align_val_t) noexcept { countedFree(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { countedFree(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { countedFree(p); }
// NOLINTEND

namespace sig = hvda::signals;
using namespace hvda;
using namespace std::chrono_literals;

namespace
{
constexpr auto kWait = 60000ms;

struct Fixture
{
    AudioBuffer src;
    PitchTrack track;
    std::vector<Segment> segs;
    PitchMarks pm;
};

const Fixture& fixture()
{
    static const Fixture f = [] {
        Fixture x;
        const double sr = 48000.0;
        const std::array<double, 3> fm = {700.0, 1200.0, 2600.0};
        x.src = sig::concat({sig::basicSequence(sr), sig::vowel(300.0, fm, 0.4, sr), sig::silence(0.2, sr)});
        const float* p = x.src.data[0].data();
        x.track = trackPitch(p, x.src.frames(), sr);
        x.segs = classifySegments(p, x.src.frames(), sr, x.track);
        x.pm = findPitchMarks(p, x.src.frames(), sr, x.track, x.segs);
        return x;
    }();
    return f;
}

RenderInputs inputsFor(const Fixture& f, PitchMap pitch, PitchMap formant)
{
    RenderInputs in;
    in.source = &f.src;
    in.track = &f.track;
    in.segments = &f.segs;
    in.marks = &f.pm;
    in.pitch = std::move(pitch);
    in.formant = std::move(formant);
    return in;
}

/// The whole-file offline render: GrainEngine over everything, then FormantCorrector over everything.
AudioBuffer offlineRender(const Fixture& f, const RenderInputs& in)
{
    GrainEngine eng(f.src.sampleRate);
    AudioBuffer out;
    eng.process(f.src, f.pm, f.segs, in.pitch, TimeMap{}, out, 0, eng.outputLength(f.src, f.segs, in.pitch, TimeMap{}));
    FormantCorrector fc(f.src.sampleRate, in.formantFftSize);
    fc.apply(f.src, out, f.track, in.pitch, f.segs, in.formant);
    return out;
}

AudioBuffer readAll(const RenderCache& c, int block = 4096)
{
    AudioBuffer b;
    b.sampleRate = c.sampleRate();
    b.channels = c.channels();
    b.data.assign(static_cast<size_t>(c.channels()), std::vector<float>(static_cast<size_t>(c.length())));
    std::vector<float*> ptrs(static_cast<size_t>(c.channels()));
    for (int64_t p = 0; p < c.length(); p += block)
    {
        const int n = static_cast<int>(std::min<int64_t>(block, c.length() - p));
        for (size_t ch = 0; ch < ptrs.size(); ++ch)
            ptrs[ch] = b.data[ch].data() + p;
        c.read(p, ptrs.data(), c.channels(), n);
    }
    return b;
}

bool bitEqual(const std::vector<float>& a, size_t aOff, const std::vector<float>& b, size_t bOff, size_t n)
{
    return std::memcmp(a.data() + aOff, b.data() + bOff, n * sizeof(float)) == 0;
}

/// Simple fills for scheduling tests: every sample of a region = 0.1 * editRev.
AudioBuffer constSource(int64_t n, float v = -0.25f)
{
    AudioBuffer b;
    b.channels = 1;
    b.data.assign(1, std::vector<float>(static_cast<size_t>(n), v));
    return b;
}
float fillValue(uint64_t rev) { return 0.1f * static_cast<float>(rev); }
void fillOut(const RenderRegion& r, AudioBuffer& out)
{
    out.channels = 1;
    out.data.assign(1, std::vector<float>(static_cast<size_t>(r.end - r.start), fillValue(r.editRev)));
}

struct Gate
{
    std::mutex m;
    std::condition_variable cv;
    bool open = false;
    void wait()
    {
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [&] { return open; });
    }
    void release()
    {
        {
            std::lock_guard<std::mutex> lk(m);
            open = true;
        }
        cv.notify_all();
    }
};

template <class Pred>
bool eventually(Pred p, std::chrono::milliseconds limit = 10000ms)
{
    const auto t0 = std::chrono::steady_clock::now();
    while (!p())
    {
        if (std::chrono::steady_clock::now() - t0 > limit)
            return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

PitchMap rampPitch(int64_t len) { return PitchMap{{{0, 200.0f}, {len, -300.0f}}}; }
PitchMap constFormant() { return PitchMap{{{0, 100.0f}}}; }

RenderFn unitFn(const RenderInputs& in)
{
    return [&in](const RenderRegion& r, AudioBuffer& out) { renderUnit(in, r, out); };
}
} // namespace

TEST_CASE("render_passthrough_bit_identical: no edits renders the original exactly", "[render]")
{
    const Fixture& f = fixture();
    const auto len = static_cast<int64_t>(f.src.frames());
    const RenderInputs in = inputsFor(f, PitchMap{}, PitchMap{});
    RenderCache cache(f.src);
    {
        RenderScheduler sch(cache, 4, unitFn(in));
        uint64_t rev = 1;
        for (const auto& [a, b] : splitAtRunBounds(f.segs, 0, len))
            sch.invalidate({"m", a, b, rev, 0});
        REQUIRE(sch.waitFor(0, len, kWait));
    }
    REQUIRE(cache.renderedRev(0, len) == 1);
    const AudioBuffer got = readAll(cache);
    REQUIRE(got.frames() == f.src.frames());
    CHECK(bitEqual(got.data[0], 0, f.src.data[0], 0, f.src.frames()));
}

TEST_CASE("render_pending_plays_last_good: re-rendering keeps serving the previous render", "[render]")
{
    const int64_t len = 20000;
    RenderCache cache(constSource(len));
    Gate gate;
    std::atomic<int> entered2{0};
    RenderFn fn = [&](const RenderRegion& r, AudioBuffer& out) {
        if (r.editRev == 2)
        {
            entered2 = 1;
            gate.wait();
        }
        fillOut(r, out);
    };
    RenderScheduler sch(cache, 1, fn);
    float buf[4000];
    float* ch[1] = {buf};

    // Never rendered: original.
    cache.read(1000, ch, 1, 4000);
    CHECK(buf[0] == -0.25f);
    CHECK(cache.renderedRev(1000, 5000) == 0);

    sch.invalidate({"m", 1000, 5000, 1, 0});
    REQUIRE(sch.waitFor(1000, 5000, kWait));
    cache.read(1000, ch, 1, 4000);
    CHECK(buf[0] == fillValue(1));
    CHECK(buf[3999] == fillValue(1));
    cache.read(500, ch, 1, 1000); // straddles the render's start: original, then first render
    CHECK(buf[0] == -0.25f);
    CHECK(buf[499] == -0.25f);
    CHECK(buf[500] == fillValue(1));
    CHECK(cache.renderedRev(1000, 5000) == 1);
    CHECK(cache.renderedRev(0, 5000) == 0); // part of it never rendered
    CHECK_FALSE(cache.isPending(1000, 5000));

    sch.invalidate({"m", 1000, 5000, 2, 0});
    REQUIRE(eventually([&] { return entered2.load() == 1; }));
    CHECK(cache.isPending(1000, 5000));
    CHECK(cache.isPending(4999, 6000));
    CHECK_FALSE(cache.isPending(5000, 6000));
    cache.read(1000, ch, 1, 4000); // mid-render: still the first render
    CHECK(buf[0] == fillValue(1));
    CHECK(buf[3999] == fillValue(1));
    CHECK(cache.renderedRev(1000, 5000) == 1);

    gate.release();
    REQUIRE(sch.waitFor(1000, 5000, kWait));
    cache.read(1000, ch, 1, 4000);
    CHECK(buf[0] == fillValue(2));
    CHECK(cache.renderedRev(1000, 5000) == 2);
    CHECK_FALSE(cache.isPending(1000, 5000));
}

TEST_CASE("render_matches_offline: scheduler output is bit-identical to the offline render", "[render]")
{
    const Fixture& f = fixture();
    const auto len = static_cast<int64_t>(f.src.frames());
    const RenderInputs in = inputsFor(f, rampPitch(len), constFormant());
    const AudioBuffer ref = offlineRender(f, in);
    REQUIRE(static_cast<int64_t>(ref.frames()) == len);
    // The edit must actually change the audio, or the comparison proves nothing.
    REQUIRE_FALSE(bitEqual(ref.data[0], 0, f.src.data[0], 0, f.src.frames()));

    for (int workers : {1, 4, 8})
    {
        CAPTURE(workers);
        RenderCache cache(f.src);
        {
            RenderScheduler sch(cache, workers, unitFn(in));
            for (const auto& [a, b] : splitAtRunBounds(f.segs, 0, len))
                sch.invalidate({"m", a, b, 1, 0});
            REQUIRE(sch.waitFor(0, len, kWait));
        }
        const AudioBuffer got = readAll(cache);
        CHECK(bitEqual(got.data[0], 0, ref.data[0], 0, ref.frames()));
    }
}

TEST_CASE("render_subrange_equals_whole: any region, aligned to runs or not, equals the whole render", "[render]")
{
    const Fixture& f = fixture();
    const auto len = static_cast<int64_t>(f.src.frames());
    const RenderInputs in = inputsFor(f, rampPitch(len), constFormant());
    const AudioBuffer ref = offlineRender(f, in);

    std::vector<std::pair<int64_t, int64_t>> ranges = {{0, len}, {0, 1}, {len - 1, len}, {12345, 40001}};
    // Runs of Voiced/Creak segments: edges, interiors, and ranges straddling the edges.
    std::vector<std::pair<int64_t, int64_t>> runs;
    for (const auto& s : f.segs)
    {
        if (s.cls != SegmentClass::Voiced && s.cls != SegmentClass::Creak)
            continue;
        if (!runs.empty() && runs.back().second == s.start)
            runs.back().second = s.end;
        else
            runs.emplace_back(s.start, s.end);
    }
    REQUIRE(runs.size() >= 2);
    for (const auto& [a, b] : runs)
    {
        ranges.emplace_back(a, b);
        ranges.emplace_back(a + 37, a + (b - a) / 2 + 5);
        ranges.emplace_back(std::max<int64_t>(0, a - 777), a + 1500);
        ranges.emplace_back(b - 999, std::min(len, b + 2222));
        ranges.emplace_back(a + (b - a) / 3, a + (b - a) / 3 + 3);
    }
    uint32_t s = 12345u;
    for (int i = 0; i < 12; ++i)
    {
        s = s * 1664525u + 1013904223u;
        const int64_t a = static_cast<int64_t>(s % static_cast<uint32_t>(len - 1));
        s = s * 1664525u + 1013904223u;
        const int64_t b = std::min(len, a + 1 + static_cast<int64_t>(s % 30000u));
        ranges.emplace_back(a, b);
    }
    for (const auto& [a, b] : ranges)
    {
        CAPTURE(a, b);
        AudioBuffer out;
        renderUnit(in, {"m", a, b, 1, 0}, out);
        REQUIRE(static_cast<int64_t>(out.frames()) == b - a);
        REQUIRE(bitEqual(out.data[0], 0, ref.data[0], static_cast<size_t>(a), static_cast<size_t>(b - a)));
    }

    // Through the scheduler, with arbitrary (non run-aligned) disjoint pieces rendered concurrently.
    RenderCache cache(f.src);
    {
        RenderScheduler sch(cache, 4, unitFn(in));
        const int64_t step = 7919;
        for (int64_t a = 0; a < len; a += step)
            sch.invalidate({"m", a, std::min(len, a + step), 1, 0});
        REQUIRE(sch.waitFor(0, len, kWait));
    }
    const AudioBuffer got = readAll(cache);
    CHECK(bitEqual(got.data[0], 0, ref.data[0], 0, ref.frames()));
}

TEST_CASE("render_block_size_invariant: read() blocks of 16 / 33 / 4096 give the same audio", "[render]")
{
    const Fixture& f = fixture();
    const auto len = static_cast<int64_t>(f.src.frames());
    const RenderInputs in = inputsFor(f, PitchMap{{{0, 250.0f}}}, PitchMap{});
    RenderCache cache(f.src);
    {
        RenderScheduler sch(cache, 2, unitFn(in));
        const auto units = splitAtRunBounds(f.segs, 0, len);
        for (size_t i = 0; i < units.size(); i += 2) // every other unit: the rest stays original
            sch.invalidate({"m", units[i].first, units[i].second, 1, 0});
        REQUIRE(sch.waitFor(0, len, kWait));
    }
    const AudioBuffer whole = [&] {
        AudioBuffer b;
        b.data.assign(1, std::vector<float>(static_cast<size_t>(len)));
        float* p[1] = {b.data[0].data()};
        cache.read(0, p, 1, static_cast<int>(len));
        return b;
    }();
    REQUIRE_FALSE(bitEqual(whole.data[0], 0, f.src.data[0], 0, f.src.frames())); // some rendered
    for (int block : {16, 33, 4096})
    {
        CAPTURE(block);
        const AudioBuffer got = readAll(cache, block);
        CHECK(bitEqual(got.data[0], 0, whole.data[0], 0, whole.frames()));
    }
}

TEST_CASE("render_cancel_safe: concurrent invalidate / cancel / read / destroy, stale results never win", "[render][tsan]")
{
    const int64_t len = 48000;

    SECTION("a stale render never overwrites a newer one")
    {
        RenderCache cache(constSource(len));
        Gate gate;
        std::atomic<int> started1{0}, done{0};
        {
            RenderFn fn = [&](const RenderRegion& r, AudioBuffer& out) {
                if (r.editRev == 1)
                {
                    started1 = 1;
                    gate.wait();
                }
                fillOut(r, out);
                ++done;
            };
            RenderScheduler sch(cache, 2, fn);
            sch.invalidate({"m", 100, 9000, 1, 0});
            REQUIRE(eventually([&] { return started1.load() == 1; }));
            sch.invalidate({"m", 100, 9000, 2, 0}); // supersedes the running rev-1 job
            REQUIRE(sch.waitFor(100, 9000, kWait));
            CHECK(cache.renderedRev(100, 9000) == 2);
            gate.release(); // the stale rev-1 render now finishes
            REQUIRE(eventually([&] { return done.load() == 2; }));
        }
        CHECK(cache.renderedRev(100, 9000) == 2);
        const AudioBuffer got = readAll(cache);
        CHECK(got.data[0][100] == fillValue(2));
        CHECK(got.data[0][8999] == fillValue(2));
    }

    SECTION("an older invalidate never displaces a newer job")
    {
        RenderCache cache(constSource(len));
        Gate gate;
        RenderFn fn = [&](const RenderRegion& r, AudioBuffer& out) {
            if (r.editRev == 5)
                gate.wait();
            fillOut(r, out);
        };
        {
            RenderScheduler sch(cache, 1, fn);
            sch.invalidate({"m", 0, 1000, 5, 0});
            sch.invalidate({"m", 0, 1000, 3, 0}); // older: ignored
            gate.release();
            REQUIRE(sch.waitFor(0, 1000, kWait));
        }
        CHECK(cache.renderedRev(0, 1000) == 5);
    }

    SECTION("hammering from several threads is race-free and ends consistent")
    {
        RenderCache cache(constSource(len));
        std::atomic<uint64_t> rev{0};
        std::atomic<bool> stop{false};
        std::atomic<long> badSamples{0};
        {
            RenderFn fn = [](const RenderRegion& r, AudioBuffer& out) {
                std::this_thread::yield();
                fillOut(r, out);
            };
            RenderScheduler sch(cache, 4, fn);
            std::vector<std::thread> th;
            for (int t = 0; t < 2; ++t)
                th.emplace_back([&, t] {
                    uint32_t s = 77u + static_cast<uint32_t>(t);
                    while (!stop)
                    {
                        s = s * 1664525u + 1013904223u;
                        const int64_t a = static_cast<int64_t>(s % 40000u);
                        s = s * 1664525u + 1013904223u;
                        const int64_t b = a + 1 + static_cast<int64_t>(s % 8000u);
                        sch.invalidate({"m", a, b, rev.fetch_add(1) + 1, 0});
                    }
                });
            th.emplace_back([&] {
                while (!stop)
                {
                    sch.cancelAll();
                    std::this_thread::sleep_for(2ms);
                }
            });
            th.emplace_back([&] {
                int64_t p = 0;
                while (!stop)
                {
                    sch.setPriorityWindow(p, p + 4096);
                    p = (p + 5000) % len;
                    std::this_thread::yield();
                }
            });
            th.emplace_back([&] { // audio-thread stand-in
                std::vector<float> buf(512);
                float* ch[1] = {buf.data()};
                int64_t p = 0;
                while (!stop)
                {
                    cache.read(p, ch, 1, 512);
                    (void)cache.isPending(p, p + 512);
                    (void)cache.renderedRev(p, p + 512);
                    for (float v : buf)
                    {
                        const float k = v / 0.1f;
                        if (v != -0.25f && !(v > 0.0f && std::fabs(k - std::round(k)) < 1e-2f))
                            ++badSamples;
                    }
                    p = (p + 512) % (len - 512);
                }
            });
            std::this_thread::sleep_for(400ms);
            stop = true;
            for (auto& t : th)
                t.join();
            sch.cancelAll();
            CHECK(sch.waitFor(0, len, kWait));
            CHECK_FALSE(cache.isPending(0, len));
            // Whatever survived, a final full invalidate converges to its revision.
            const uint64_t finalRev = rev.load() + 1000;
            sch.invalidate({"m", 0, len, finalRev, 0});
            REQUIRE(sch.waitFor(0, len, kWait));
            CHECK(cache.renderedRev(0, len) == finalRev);
        }
        CHECK(badSamples.load() == 0);
    }

    SECTION("destroying a scheduler with queued and running jobs does not deadlock")
    {
        RenderCache cache(constSource(len));
        for (int i = 0; i < 20; ++i)
        {
            RenderFn fn = [](const RenderRegion& r, AudioBuffer& out) {
                std::this_thread::sleep_for(1ms);
                fillOut(r, out);
            };
            RenderScheduler sch(cache, 3, fn);
            for (int k = 0; k < 40; ++k)
                sch.invalidate({"m", k * 500, k * 500 + 400, static_cast<uint64_t>(i + 1), 0});
        }
        CHECK_FALSE(cache.isPending(0, len)); // destruction cancels everything it queued
    }
}

TEST_CASE("render_priority_window_runs_first: setPriorityWindow reorders the queue", "[render]")
{
    RenderCache cache(constSource(60000));
    Gate gate;
    std::mutex m;
    std::vector<int64_t> order;
    std::atomic<int> enteredBlocker{0};
    RenderFn fn = [&](const RenderRegion& r, AudioBuffer& out) {
        if (r.start == 50000)
        {
            enteredBlocker = 1;
            gate.wait(); // the blocker holds the single worker while the queue builds up
        }
        {
            std::lock_guard<std::mutex> lk(m);
            order.push_back(r.start);
        }
        fillOut(r, out);
    };
    {
        RenderScheduler sch(cache, 1, fn);
        sch.invalidate({"m", 50000, 51000, 1, 0});
        REQUIRE(eventually([&] { return enteredBlocker.load() == 1; }));
        sch.invalidate({"m", 0, 1000, 1, 0});
        sch.invalidate({"m", 10000, 11000, 1, 0});
        sch.invalidate({"m", 20000, 21000, 1, 0});
        sch.setPriorityWindow(20500, 22000);
        gate.release();
        REQUIRE(sch.waitFor(0, 60000, kWait));
    }
    REQUIRE(order.size() == 4);
    CHECK(order[0] == 50000);
    CHECK(order[1] == 20000);
    CHECK(order[2] == 0);
    CHECK(order[3] == 10000);
}

TEST_CASE("render_read_no_alloc: read() / isPending() / renderedRev() never allocate", "[render]")
{
    static_assert(noexcept(std::declval<const RenderCache&>().read(0, nullptr, 0, 0)));
    static_assert(noexcept(std::declval<const RenderCache&>().isPending(0, 0)));
    static_assert(noexcept(std::declval<const RenderCache&>().renderedRev(0, 0)));

    const int64_t len = 30000;
    RenderCache cache(constSource(len));
    {
        RenderScheduler sch(cache, 2, fillOut);
        sch.invalidate({"m", 1000, 9000, 1, 0});
        sch.invalidate({"m", 12000, 20000, 2, 0});
        REQUIRE(sch.waitFor(0, len, kWait));
        sch.invalidate({"m", 5000, 15000, 3, 0}); // fragments the piece table
        REQUIRE(sch.waitFor(0, len, kWait));
    }
    std::vector<float> a(4096), b(4096);
    float* ch[2] = {a.data(), b.data()};
    volatile long sink = 0;

    g_allocCount = 0;
    g_countAllocs = true;
    for (int64_t p = -100; p < len + 100; p += 777)
    {
        cache.read(p, ch, 2, 4096);
        sink = sink + (cache.isPending(p, p + 4096) ? 1 : 0) + static_cast<long>(cache.renderedRev(p, p + 4096));
    }
    for (int n : {1, 16, 33})
        cache.read(5000, ch, 1, n);
    g_countAllocs = false;
    CHECK(g_allocCount.load() == 0);
    (void)sink;
}

TEST_CASE("render_fn_failure_is_contained: a throwing RenderFn never kills the process or the last good render", "[render]")
{
    const int64_t len = 20000;
    RenderCache cache(constSource(len));
    std::atomic<bool> fail{false}, badSize{false};
    RenderFn fn = [&](const RenderRegion& r, AudioBuffer& out) {
        if (fail)
            throw std::runtime_error("render failed");
        fillOut(r, out);
        if (badSize)
            out.data[0].pop_back(); // rejected by publish()
    };
    RenderScheduler sch(cache, 2, fn);
    float buf[1000];
    float* ch[1] = {buf};

    sch.invalidate({"m", 1000, 2000, 1, 0});
    REQUIRE(sch.waitFor(1000, 2000, kWait));
    CHECK(sch.failedJobs() == 0);

    fail = true;
    sch.invalidate({"m", 1000, 2000, 2, 0});
    CHECK_FALSE(sch.waitFor(1000, 2000, kWait)); // idle, but not a success
    CHECK(sch.failedJobs() == 1);
    CHECK_FALSE(cache.isPending(1000, 2000));
    cache.read(1000, ch, 1, 1000); // last good keeps playing
    CHECK(buf[0] == fillValue(1));
    CHECK(cache.renderedRev(1000, 2000) == 1);
    CHECK(sch.waitFor(5000, 6000, kWait)); // unrelated span unaffected

    fail = false;
    badSize = true;
    sch.invalidate({"m", 1000, 2000, 3, 0});
    CHECK_FALSE(sch.waitFor(1000, 2000, kWait)); // publish rejected the output
    CHECK(sch.failedJobs() == 2);
    CHECK(cache.renderedRev(1000, 2000) == 1);

    badSize = false; // recovery
    sch.invalidate({"m", 1000, 2000, 4, 0});
    REQUIRE(sch.waitFor(1000, 2000, kWait));
    cache.read(1000, ch, 1, 1000);
    CHECK(buf[0] == fillValue(4));
    CHECK(cache.renderedRev(1000, 2000) == 4);
}

TEST_CASE("render_superseded_is_not_failure: a render fully covered by a newer publish does not fail waitFor", "[render]")
{
    const int64_t len = 20000;
    RenderCache cache(constSource(len));
    // A newer render already owns [1000, 2000).
    AudioBuffer newer;
    fillOut({"m", 1000, 2000, 5, 0}, newer);
    REQUIRE(cache.publishResult({"m", 1000, 2000, 5, 0}, std::move(newer)) == RenderCache::PublishResult::Published);
    // Direct API: an older buffer is Superseded (publish() keeps reporting false for it).
    AudioBuffer older;
    fillOut({"m", 1000, 2000, 3, 0}, older);
    AudioBuffer older2 = older;
    CHECK(cache.publishResult({"m", 1000, 2000, 3, 0}, std::move(older)) == RenderCache::PublishResult::Superseded);
    CHECK_FALSE(cache.publish({"m", 1000, 2000, 3, 0}, std::move(older2)));
    // Scheduler with a non-monotone (older) revision: the job's publish is fully superseded, which is
    // success, so an offline bounce waiting on it does not fail spuriously.
    RenderScheduler sch(cache, 2, [](const RenderRegion& r, AudioBuffer& out) { fillOut(r, out); });
    sch.invalidate({"m", 1000, 2000, 3, 0});
    CHECK(sch.waitFor(1000, 2000, kWait));
    CHECK(sch.failedJobs() == 0);
    CHECK(cache.renderedRev(1000, 2000) == 5);
}

TEST_CASE("render_shared_pool: many schedulers share one fixed set of worker threads", "[render][tsan]")
{
    const int64_t len = 20000;
    std::mutex idsMu;
    std::vector<std::thread::id> ids;
    RenderFn fn = [&](const RenderRegion& r, AudioBuffer& out) {
        {
            std::lock_guard<std::mutex> lk(idsMu);
            if (std::find(ids.begin(), ids.end(), std::this_thread::get_id()) == ids.end())
                ids.push_back(std::this_thread::get_id());
        }
        fillOut(r, out);
    };
    RenderPool pool(3);
    {
        std::vector<std::unique_ptr<RenderCache>> caches;
        std::vector<std::unique_ptr<RenderScheduler>> schedulers;
        for (int m = 0; m < 12; ++m)
        {
            caches.push_back(std::make_unique<RenderCache>(constSource(len)));
            schedulers.push_back(std::make_unique<RenderScheduler>(*caches.back(), pool, fn));
        }
        CHECK(pool.attachedCount() == 12);
        for (int m = 0; m < 12; ++m)
            for (int64_t a = 0; a < len; a += 2500)
                schedulers[static_cast<size_t>(m)]->invalidate({"m", a, a + 2500, 1 + static_cast<uint64_t>(m), 0});
        for (int m = 0; m < 12; ++m)
        {
            REQUIRE(schedulers[static_cast<size_t>(m)]->waitFor(0, len, kWait));
            CHECK(caches[static_cast<size_t>(m)]->renderedRev(0, len) == 1 + static_cast<uint64_t>(m));
        }
        // Destroy half while the rest keep working.
        for (int m = 0; m < 6; ++m)
            schedulers[static_cast<size_t>(m)]->invalidate({"m", 0, len, 100, 0});
        schedulers.erase(schedulers.begin(), schedulers.begin() + 6);
        CHECK(pool.attachedCount() == 6);
        for (auto& s : schedulers)
        {
            s->invalidate({"m", 0, len, 200, 0});
            REQUIRE(s->waitFor(0, len, kWait));
        }
        schedulers.clear();
    }
    CHECK(pool.attachedCount() == 0);
    CHECK(pool.workers() == 3);
    CHECK(ids.size() <= 3); // never workers x schedulers
}
