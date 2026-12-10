#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

#include <hvda/plugin/CaptureEngine.h>
#include <hvda/plugin/PeerRegistry.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
#include <random>
#include <thread>
#include <vector>

// HVDA Editor for Logic (non-ARA, auto-capture): CaptureEngine end to end, driven the way the JUCE shell
// drives it (processBlock with the host playhead, get/setStateInformation, the editor timer). A separate
// executable because it replaces global operator new for the audio-thread allocation test.

// ---- allocation hook (as render_read_no_alloc): counts operator new / delete on a thread that set
// g_countAllocs.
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

using namespace hvda;
using namespace hvda::plugin;
using namespace hvda::test;
using namespace std::chrono_literals;

namespace
{
constexpr auto kWait = 120000ms; // Debug ASan analyses slowly
constexpr double kSr = 48000.0;

int64_t sec(double s)
{
    return static_cast<int64_t>(std::llround(s * kSr));
}

bool bitEqual(float a, float b)
{
    return std::memcmp(&a, &b, sizeof a) == 0;
}

/// The host's track: a sung-like timeline (silence, two phrases on different pitches).
AudioBuffer timelineTrack(int channels = 1)
{
    auto a = phrase(kSr, 220.0, 330.0);
    auto b = phrase(kSr, 262.0, 392.0);
    AudioBuffer t;
    t.sampleRate = kSr;
    t.channels = channels;
    t.data.assign(static_cast<size_t>(channels), {});
    std::vector<float> mono(static_cast<size_t>(sec(0.2)), 0.0f);
    mono.insert(mono.end(), a->data[0].begin(), a->data[0].end());
    mono.insert(mono.end(), b->data[0].begin(), b->data[0].end());
    for (int c = 0; c < channels; ++c)
    {
        t.data[static_cast<size_t>(c)] = mono;
        if (c == 1)
            for (auto& v : t.data[1])
                v *= 0.5f;
    }
    return t;
}

CaptureEngine::Config testConfig(const std::filesystem::path& root)
{
    CaptureEngine::Config c;
    c.capturesRoot = root;
    c.confirmSeconds = 0.02;
    c.idleRefreshSeconds = 0.02;
    c.refreshSeconds = 1000.0; // refresh only when capture idles (deterministic for the tests)
    c.renderWorkers = 2;
    c.analysisWorkers = 1;
    c.offlineTimeout = kWait;
    return c;
}

/// What the host plays at timeline position p (silence outside the track).
float inputAt(const AudioBuffer& tl, int c, int64_t p)
{
    if (p < 0 || p >= static_cast<int64_t>(tl.frames()))
        return 0.0f;
    return tl.data[static_cast<size_t>(std::min<int>(c, static_cast<int>(tl.data.size()) - 1))][static_cast<size_t>(p)];
}

using Planar = std::vector<std::vector<float>>;

/// Plays [from, to) through the engine in host blocks, the way the shell's processBlock does. Returns the
/// output (planar, to - from frames). `stopAfter` sends one stopped block afterwards.
Planar play(CaptureEngine& e, const AudioBuffer& tl, int64_t from, int64_t to, int block, bool realtime = true,
            bool stopAfter = true, const std::function<float(int, int64_t, float)>& alter = {})
{
    const int ch = static_cast<int>(tl.data.size());
    Planar out(static_cast<size_t>(ch), std::vector<float>(static_cast<size_t>(std::max<int64_t>(0, to - from)), 0.0f));
    Planar io(static_cast<size_t>(ch), std::vector<float>(static_cast<size_t>(block), 0.0f));
    std::vector<float*> ptrs(static_cast<size_t>(ch));
    for (int64_t pos = from; pos < to; pos += block)
    {
        const int n = static_cast<int>(std::min<int64_t>(block, to - pos));
        for (int c = 0; c < ch; ++c)
        {
            for (int i = 0; i < n; ++i)
            {
                float v = inputAt(tl, c, pos + i);
                if (alter)
                    v = alter(c, pos + i, v);
                io[static_cast<size_t>(c)][static_cast<size_t>(i)] = v;
            }
            ptrs[static_cast<size_t>(c)] = io[static_cast<size_t>(c)].data();
        }
        e.process(ptrs.data(), ch, n, CaptureTransport{true, true, pos}, realtime);
        for (int c = 0; c < ch; ++c)
            std::copy(io[static_cast<size_t>(c)].begin(), io[static_cast<size_t>(c)].begin() + n,
                      out[static_cast<size_t>(c)].begin() + (pos - from));
    }
    if (stopAfter)
    {
        for (int c = 0; c < ch; ++c)
            ptrs[static_cast<size_t>(c)] = io[static_cast<size_t>(c)].data();
        e.process(ptrs.data(), ch, std::min(block, 64), CaptureTransport{false, true, to}, realtime);
    }
    return out;
}

/// The capture WAV as written (interleaved float32 after the 44-byte header).
struct CaptureFile
{
    int channels = 0;
    int64_t frames = 0;
    std::vector<float> data;
    float at(int c, int64_t f) const { return f < frames ? data[static_cast<size_t>(f * channels + c)] : 0.0f; }
};
CaptureFile readCapture(const std::filesystem::path& file)
{
    CaptureFile cf;
    std::ifstream in(file, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    REQUIRE(bytes.size() >= 44);
    REQUIRE(std::memcmp(bytes.data(), "RIFF", 4) == 0);
    REQUIRE(std::memcmp(bytes.data() + 8, "WAVE", 4) == 0);
    cf.channels = static_cast<unsigned char>(bytes[22]);
    cf.frames = static_cast<int64_t>((bytes.size() - 44) / (static_cast<size_t>(cf.channels) * 4));
    cf.data.resize(static_cast<size_t>(cf.frames * cf.channels));
    std::memcpy(cf.data.data(), bytes.data() + 44, cf.data.size() * sizeof(float));
    return cf;
}

std::vector<IntervalSet::Interval> spansOf(const CaptureEngine& e)
{
    std::vector<IntervalSet::Interval> v;
    for (const auto& s : e.status().spans)
        v.emplace_back(s.start, s.end);
    return v;
}

/// The rendered (processed) audio the core serves at timeline position p, channel c.
float renderedAt(const CaptureEngine& e, int c, int64_t p)
{
    auto g = e.handle()->acquire();
    REQUIRE(g);
    float v = 0.0f;
    std::vector<float> chans(static_cast<size_t>(g->cache->channels()));
    std::vector<float*> ptrs(chans.size());
    for (size_t k = 0; k < chans.size(); ++k)
        ptrs[k] = &chans[k];
    g->cache->read(p, ptrs.data(), static_cast<int>(ptrs.size()), 1);
    v = chans[static_cast<size_t>(std::min<int>(c, static_cast<int>(chans.size()) - 1))];
    return v;
}
} // namespace

TEST_CASE("capture_places_audio_on_timeline: playhead jumps, loops and two passes merge", "[capture]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(2);
    CaptureEngine e(testConfig(dir.path));
    e.prepare(kSr, 512, 2);
    CHECK_FALSE(e.status().captured); // armed: nothing to press

    // pass 1: a section, then a locate (jump) to a later section
    play(e, tl, sec(0.5), sec(1.0), 512, true, false);
    play(e, tl, sec(1.8), sec(2.2), 480); // the playhead jumped: no stop in between
    // a cycle (loop) over [1.2 s, 1.4 s), played twice: the second lap matches what is stored
    play(e, tl, sec(1.2), sec(1.4), 256, true, false);
    play(e, tl, sec(1.2), sec(1.4), 256);
    // a scrub / stutter shorter than confirmSeconds is never captured
    play(e, tl, sec(0.1), sec(0.1) + 300, 300);
    REQUIRE(e.waitUntilSettled(kWait));
    CHECK(spansOf(e) == std::vector<IntervalSet::Interval>{{sec(0.5), sec(1.0)}, {sec(1.2), sec(1.4)}, {sec(1.8), sec(2.2)}});
    CHECK(e.status().changes == 0); // the second lap was the same audio
    for (const auto& s : e.status().spans)
        CHECK(s.state == SpanState::Ready);

    // pass 2 overlaps and bridges: everything merges into one span
    play(e, tl, sec(0.9), sec(1.9), 512);
    REQUIRE(e.waitUntilSettled(kWait));
    CHECK(spansOf(e) == std::vector<IntervalSet::Interval>{{sec(0.5), sec(2.2)}});
    CHECK(e.status().changes == 0);

    // the store holds the host's samples at their timeline positions, bit for bit, and nothing elsewhere
    const CaptureFile cf = readCapture(e.captureDir() / CaptureStore::kFileName);
    REQUIRE(cf.channels == 2);
    REQUIRE(cf.frames == sec(2.2));
    int64_t mismatches = 0, nonzeroOutside = 0;
    for (int64_t f = 0; f < cf.frames; ++f)
        for (int c = 0; c < 2; ++c)
        {
            if (f >= sec(0.5))
                mismatches += bitEqual(cf.at(c, f), inputAt(tl, c, f)) ? 0 : 1;
            else
                nonzeroOutside += cf.at(c, f) != 0.0f ? 1 : 0;
        }
    CHECK(mismatches == 0);
    CHECK(nonzeroOutside == 0);

    // the analysis sees the timeline: notes land inside the captured span
    const auto notes = e.core().notesFor(CaptureEngine::kModId);
    REQUIRE_FALSE(notes.empty());
    for (const auto& n : notes)
    {
        INFO(n.range.start << " .. " << n.range.end);
        CHECK((n.range.start >= sec(0.48) && n.range.end <= sec(2.22))); // (hop / frame granularity)
    }
}

TEST_CASE("peer_registry_active_audio_thread_no_alloc_no_lock: process() with live peer discovery running", "[capture][peers]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    CaptureEngine e(testConfig(dir.path / "caps"));
    e.prepare(kSr, 256, 1);

    // two instances discovering each other, heartbeating every few ms on a "message thread"
    PeerRegistry::Config pc;
    pc.peersDir = dir.path / "Peers";
    pc.heartbeatSeconds = 0.002;
    PeerRegistry a(pc), b(pc);
    a.setIdentity("Lead Vox", 0xff00ff00u);
    b.setIdentity("Dbl L", 0);
    std::atomic<bool> stop{false};
    std::thread msg([&] {
        while (!stop.load())
        {
            const auto st = e.status();
            std::vector<std::pair<int64_t, int64_t>> r;
            for (const auto& sp : st.spans)
                r.emplace_back(sp.start + st.timelineOrigin, sp.end + st.timelineOrigin);
            a.setCapture(st.sampleRate, r, st.captureDir.empty() ? std::string() : st.captureDir + "/capture.wav");
            a.tick();
            b.tick();
            std::this_thread::sleep_for(1ms);
        }
    });

    std::vector<float> buf(256, 0.0f);
    float* io[1] = {buf.data()};
    const auto block = [&](bool playing, int64_t pos, int n) {
        for (int i = 0; i < n; ++i)
            buf[static_cast<size_t>(i)] = inputAt(tl, 0, pos + i);
        e.process(io, 1, n, CaptureTransport{playing, true, pos}, true);
    };
    block(true, 0, 256); // warm up (first-touch)
    const long locksBefore = e.rtLockAttempts();
    g_allocCount = 0;
    g_countAllocs = true;
    for (int64_t p = 0; p < static_cast<int64_t>(tl.frames()); p += 256)
        block(true, p, 256);
    block(false, 0, 256);
    g_countAllocs = false;
    stop = true;
    msg.join();
    CHECK(g_allocCount.load() == 0);
    CHECK(e.rtLockAttempts() == locksBefore);
    CHECK(locksBefore == 0);
    REQUIRE(e.waitUntilSettled(kWait));
    a.refresh();
    CHECK(a.snapshot().total() == 2);
}

TEST_CASE("aligned_layer_overlay_audio_thread: plays the layer with no allocation, lock or wait; stale layers never play", "[capture][vocalsync]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    auto cfg = testConfig(dir.path);
    CaptureEngine e(cfg);
    e.prepare(kSr, 256, 1);
    play(e, tl, 0, static_cast<int64_t>(tl.frames()), 256);
    REQUIRE(e.waitUntilSettled(kWait));
    const auto notes = e.core().notesFor(CaptureEngine::kModId);
    REQUIRE_FALSE(notes.empty());
    REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes[0].range, 150.0f)) != 0);
    REQUIRE(e.core().waitForRender(*e.handle(), 0, static_cast<int64_t>(tl.frames()), kWait));

    const AlignSource src = e.alignSource();
    REQUIRE(src.analysis);
    REQUIRE_FALSE(src.spans.empty());
    // a layer of constant 0.25 over [0.6 s, 1.2 s)
    const int64_t a = sec(0.6), b = sec(1.2);
    const auto makeLayer = [&](uint64_t gen) {
        auto L = std::make_shared<AlignedLayer>();
        L->sourceKey = src.analysis->audio;
        L->editGeneration = gen;
        AlignedLayer::Piece pc;
        pc.start = a;
        pc.end = b;
        pc.data.assign(1, std::vector<float>(static_cast<size_t>(b - a), 0.25f));
        L->pieces.push_back(std::move(pc));
        return L;
    };
    std::vector<float> buf(256, 0.0f);
    float* io[1] = {buf.data()};
    const auto runThrough = [&](std::vector<float>* mid) {
        for (int64_t p = 0; p < static_cast<int64_t>(tl.frames()); p += 256)
        {
            for (int i = 0; i < 256; ++i)
                buf[static_cast<size_t>(i)] = inputAt(tl, 0, p + i);
            e.process(io, 1, 256, CaptureTransport{true, true, p}, true);
            if (mid != nullptr && p >= sec(0.8) && p < sec(0.8) + 256)
                mid->assign(buf.begin(), buf.end());
        }
        for (int i = 0; i < 256; ++i)
            buf[static_cast<size_t>(i)] = 0.0f;
        e.process(io, 1, 256, CaptureTransport{false, true, 0}, true);
    };

    std::vector<float> without;
    runThrough(&without);
    REQUIRE(without.size() == 256);
    CHECK(std::fabs(without[100] - 0.25f) > 1.0e-3f);

    e.publishAlignedLayer(makeLayer(e.core().editGeneration()));
    runThrough(nullptr); // warm up
    const long locksBefore = e.rtLockAttempts();
    g_allocCount = 0;
    std::vector<float> with;
    with.reserve(256); // the test's own copy must not count
    g_countAllocs = true;
    runThrough(&with);
    g_countAllocs = false;
    CHECK(g_allocCount.load() == 0);
    CHECK(e.rtLockAttempts() == locksBefore);
    REQUIRE(with.size() == 256);
    CHECK(std::fabs(with[100] - 0.25f) < 1.0e-6f); // inside the piece the layer plays

    // a layer built for older edits, or for other samples, never plays
    e.publishAlignedLayer(makeLayer(e.core().editGeneration() - 1));
    std::vector<float> stale;
    runThrough(&stale);
    CHECK(std::fabs(stale[100] - without[100]) < 1.0e-6f);
    auto other = makeLayer(e.core().editGeneration());
    auto copy = std::make_shared<AlignedLayer>(*other);
    copy->sourceKey = std::make_shared<AudioBuffer>(*src.analysis->audio);
    e.publishAlignedLayer(copy);
    std::vector<float> foreign;
    runThrough(&foreign);
    CHECK(std::fabs(foreign[100] - without[100]) < 1.0e-6f);
    // withdrawn: back to the ordinary render
    e.publishAlignedLayer(nullptr);
    std::vector<float> gone;
    runThrough(&gone);
    CHECK(std::fabs(gone[100] - without[100]) < 1.0e-6f);
    // an edit invalidates a published layer immediately
    e.publishAlignedLayer(makeLayer(e.core().editGeneration()));
    REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes[0].range, 120.0f)) != 0);
    std::vector<float> edited;
    runThrough(&edited);
    CHECK(std::fabs(edited[100] - 0.25f) > 1.0e-3f);
}

TEST_CASE("aligned_layer_overlay_declick: publishing, withdrawing or locating into a layer never steps the output", "[capture][vocalsync]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    auto cfg = testConfig(dir.path);
    CaptureEngine e(cfg);
    e.prepare(kSr, 256, 1);
    play(e, tl, 0, static_cast<int64_t>(tl.frames()), 256);
    REQUIRE(e.waitUntilSettled(kWait));
    const auto notes = e.core().notesFor(CaptureEngine::kModId);
    REQUIRE_FALSE(notes.empty());
    REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes[0].range, 150.0f)) != 0);
    REQUIRE(e.core().waitForRender(*e.handle(), 0, static_cast<int64_t>(tl.frames()), kWait));
    const AlignSource src = e.alignSource();
    REQUIRE(src.analysis);
    const int64_t a = sec(0.4), b = sec(1.6);
    const auto makeLayer = [&] {
        auto L = std::make_shared<AlignedLayer>();
        L->sourceKey = src.analysis->audio;
        L->editGeneration = e.core().editGeneration();
        AlignedLayer::Piece pc;
        pc.start = a;
        pc.end = b;
        pc.data.assign(1, std::vector<float>(static_cast<size_t>(b - a), 0.25f)); // far from the render: a step would be obvious
        L->pieces.push_back(std::move(pc));
        return L;
    };
    // blocks [from, to) through the engine; `hook(p)` runs before the block starting at p. Returns the output.
    const auto run = [&](int64_t from, int64_t to, const std::function<void(int64_t)>& hook) {
        std::vector<float> out;
        std::vector<float> buf(256, 0.0f);
        float* io[1] = {buf.data()};
        for (int64_t p = from; p < to; p += 256)
        {
            if (hook)
                hook(p);
            for (int i = 0; i < 256; ++i)
                buf[static_cast<size_t>(i)] = inputAt(tl, 0, p + i);
            e.process(io, 1, 256, CaptureTransport{true, true, p}, true);
            out.insert(out.end(), buf.begin(), buf.end());
        }
        for (int i = 0; i < 256; ++i)
            buf[static_cast<size_t>(i)] = 0.0f;
        e.process(io, 1, 256, CaptureTransport{false, true, 0}, true);
        return out;
    };
    const auto maxStep = [](const std::vector<float>& v, size_t from, size_t to) {
        float m = 0.0f;
        for (size_t i = std::max<size_t>(from, 1); i < std::min(to, v.size()); ++i)
            m = std::max(m, std::fabs(v[i] - v[i - 1]));
        return m;
    };
    const int64_t mid = sec(0.8);
    const std::vector<float> plain = run(0, sec(1.2), nullptr);
    const float natural = maxStep(plain, 0, plain.size());

    // published while the transport rolls through the piece
    const std::vector<float> pub = run(0, sec(1.2), [&](int64_t p) {
        if (p >= mid && p < mid + 256)
            e.publishAlignedLayer(makeLayer());
    });
    CHECK(maxStep(pub, static_cast<size_t>(mid) - 8, static_cast<size_t>(mid) + 600) <= natural + 0.02f);

    // withdrawn while the transport rolls through the piece
    const std::vector<float> wd = run(0, sec(1.2), [&](int64_t p) {
        if (p >= mid && p < mid + 256)
            e.publishAlignedLayer(nullptr);
    });
    CHECK(maxStep(wd, static_cast<size_t>(mid) - 8, static_cast<size_t>(mid) + 600) <= natural + 0.02f);

    // a locate into the piece: the block after the first one switches from the plain render to the layer
    e.publishAlignedLayer(makeLayer());
    const std::vector<float> loc = run(mid, mid + 8 * 256, nullptr);
    CHECK(maxStep(loc, 1, loc.size()) <= natural + 0.02f);
}

TEST_CASE("capture_audio_thread_no_alloc_no_lock: process() never allocates, locks or waits", "[capture]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    auto cfg = testConfig(dir.path);
    cfg.fifoSeconds = 0.5;
    CaptureEngine e(cfg);
    e.prepare(kSr, 256, 1);

    // capture + analyse once, with an edit, so the processed-playback path runs too
    play(e, tl, 0, static_cast<int64_t>(tl.frames()), 256);
    REQUIRE(e.waitUntilSettled(kWait));
    const auto notes = e.core().notesFor(CaptureEngine::kModId);
    REQUIRE_FALSE(notes.empty());
    REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes[0].range, 150.0f)) != 0);
    REQUIRE(e.core().waitForRender(*e.handle(), 0, static_cast<int64_t>(tl.frames()), kWait));
    REQUIRE_FALSE(e.playableSpans().empty());

    std::vector<float> buf(256, 0.0f);
    float* io[1] = {buf.data()};
    const auto block = [&](bool playing, int64_t pos, int n) {
        for (int i = 0; i < n; ++i)
            buf[static_cast<size_t>(i)] = inputAt(tl, 0, pos + i);
        e.process(io, 1, n, CaptureTransport{playing, true, pos}, true);
    };

    const long locksBefore = e.rtLockAttempts();
    g_allocCount = 0;
    g_countAllocs = true;
    for (int64_t p = 0; p < static_cast<int64_t>(tl.frames()); p += 256) // processed playback + capture compare
        block(true, p, 256);
    block(false, 0, 256);                       // stop marker
    for (int64_t p = sec(3.0); p < sec(3.2); p += 100) // new capture past the end, odd block size
        block(true, p, 100);
    block(true, sec(0.7), 256);                 // locate
    block(true, -512, 256);                     // pre-roll (negative positions)
    g_countAllocs = false;
    CHECK(g_allocCount.load() == 0);

    // The worker parked while HOLDING the engine lock: the audio thread still never takes it, never
    // waits, and a full FIFO drops blocks (counted) instead of blocking.
    e.pauseWorkerForTest(true);
    g_allocCount = 0;
    g_countAllocs = true;
    for (int64_t p = 0; p < sec(1.5); p += 256) // > fifoSeconds of audio: the FIFO fills
        block(true, p, 256);
    g_countAllocs = false;
    CHECK(g_allocCount.load() == 0);
    CHECK(e.rtLockAttempts() == locksBefore);
    CHECK(locksBefore == 0);
    e.pauseWorkerForTest(false);
    CHECK(e.status().droppedBlocks > 0);
    REQUIRE(e.waitUntilSettled(kWait)); // the dropped span was already captured; nothing is lost
}

TEST_CASE("capture_change_detection_tolerance: float noise never re-captures, a real change marks the span stale", "[capture]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    auto cfg = testConfig(dir.path);
    cfg.idleRefreshSeconds = 1.0e6; // refresh only on request: the stale state is observable
    CaptureEngine e(cfg);
    e.prepare(kSr, 512, 1);
    const int64_t len = static_cast<int64_t>(tl.frames());

    play(e, tl, 0, len, 512);
    REQUIRE(e.waitUntilCaptured(kWait)); // everything committed before asking (a request needs new frames)
    e.requestReanalysis();
    REQUIRE(e.waitUntilSettled(kWait));
    const auto notes = e.core().notesFor(CaptureEngine::kModId);
    REQUIRE(notes.size() >= 2);
    REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes.back().range, 120.0f)) != 0);
    const uint64_t loads = e.core().sourceStatus(CaptureEngine::kSourceId).loads;
    const CaptureFile before = readCapture(e.captureDir() / CaptureStore::kFileName);

    // the float-noise twin: the same audio with ~1e-6 of noise (a different but equivalent render path)
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> noise(-2.0e-6f, 2.0e-6f);
    REQUIRE(e.core().waitForRender(*e.handle(), 0, len, kWait));
    const Planar noisy = play(e, tl, 0, len, 512, true, true, [&](int, int64_t, float v) { return v * (1.0f + 1.0e-7f) + noise(rng); });
    // the pass output: float noise never switches the output to the live input (processed everywhere)
    int64_t notRendered = 0;
    // (the last crossfadeSeconds fade back to the live input: no render exists past the capture's end)
    for (int64_t p = 0; p < len - sec(0.01); ++p)
        notRendered += bitEqual(noisy[0][static_cast<size_t>(p)], renderedAt(e, 0, p)) ? 0 : 1;
    CHECK(notRendered == 0);
    e.requestReanalysis();
    REQUIRE(e.waitUntilSettled(kWait));
    CHECK(e.status().changes == 0);
    CHECK(e.status().liveOverrides == 0);
    CHECK(e.core().sourceStatus(CaptureEngine::kSourceId).loads == loads); // no re-read, no re-analysis
    for (const auto& s : e.status().spans)
        CHECK(s.state == SpanState::Ready);
    const CaptureFile same = readCapture(e.captureDir() / CaptureStore::kFileName);
    CHECK(same.data == before.data); // nothing re-written

    // a real change: the user re-recorded the second phrase a fourth higher
    const int64_t c0 = sec(1.3), c1 = sec(2.4);
    const auto alt = phrase(kSr, 349.0, 523.0);
    const auto changed = [&](int, int64_t p, float v) {
        return p >= c0 && p < c1 && p - c0 < static_cast<int64_t>(alt->frames()) ? alt->data[0][static_cast<size_t>(p - c0)] : v;
    };
    const Planar pass = play(e, tl, 0, len, 512, true, true, changed);
    // the same pass already plays the new take where it differs from the analysed one (never stale)
    int64_t stale = 0;
    for (const auto& [w0, w1] : {std::pair<int64_t, int64_t>{c0 + sec(0.13), c0 + sec(0.47)}, {c0 + sec(0.63), c0 + sec(0.97)}})
        for (int64_t p = w0; p < w1; ++p)
            stale += bitEqual(pass[0][static_cast<size_t>(p)], changed(0, p, inputAt(tl, 0, p))) ? 0 : 1;
    CHECK(stale == 0);
    REQUIRE(e.waitUntilCaptured(kWait)); // the worker compares asynchronously
    const CaptureStatus st = e.status();
    CHECK(st.changes > 0);
    REQUIRE(st.spans.size() == 1);
    CHECK(st.spans[0].state == SpanState::Changed);
    // the stale span stops playing the old render (live input there); the rest still plays processed
    const IntervalSet playable = e.playableSpans();
    // (only the sung parts changed: the silences around and between the vowels are the same audio)
    CHECK_FALSE(playable.overlaps(c0 + sec(0.12), c0 + sec(0.48)));
    CHECK_FALSE(playable.overlaps(c0 + sec(0.62), c0 + sec(0.98)));
    CHECK(playable.contains(0, c0 - 1024));
    // and it was re-captured on that pass
    const CaptureFile after = readCapture(e.captureDir() / CaptureStore::kFileName);
    int64_t diffs = 0;
    for (int64_t f = c0 + 512; f < std::min<int64_t>(c1, c0 + static_cast<int64_t>(alt->frames())) - 512; ++f)
        diffs += bitEqual(after.at(0, f), alt->data[0][static_cast<size_t>(f - c0)]) ? 0 : 1;
    CHECK(diffs == 0);

    // re-analysis: the span plays processed audio again; the edit there is kept (rebinding rules)
    e.requestReanalysis();
    REQUIRE(e.waitUntilSettled(kWait));
    CHECK(e.status().spans[0].state == SpanState::Ready);
    CHECK(e.core().sourceStatus(CaptureEngine::kSourceId).loads > loads);
    CHECK(e.core().editSnapshot(CaptureEngine::kModId).noteEdits.size() == 1);
}

TEST_CASE("capture_playback_aligned_and_bit_identical_to_render: RenderCache over captured spans, live elsewhere", "[capture]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    CaptureEngine e(testConfig(dir.path));
    e.prepare(kSr, 512, 1);
    const int64_t len = static_cast<int64_t>(tl.frames());

    // capture only part of the track
    const int64_t cap0 = sec(0.15), cap1 = sec(1.75);
    play(e, tl, cap0, cap1, 512);
    REQUIRE(e.waitUntilSettled(kWait));
    const auto notes = e.core().notesFor(CaptureEngine::kModId);
    REQUIRE(notes.size() >= 2);
    REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes[0].range, 200.0f)) != 0);
    REQUIRE(e.core().waitForRender(*e.handle(), 0, len, kWait));
    REQUIRE(e.playableSpans().intervals() == std::vector<IntervalSet::Interval>{{cap0, cap1}});

    // play the whole track with an odd block size, then a locate into the middle of a block grid
    for (int block : {333, 512})
    {
        const Planar out = play(e, tl, 0, len, block);
        int64_t bad = 0, processedDiffers = 0;
        for (int64_t p = 0; p < len; ++p)
        {
            const float got = out[0][static_cast<size_t>(p)];
            const bool captured = p >= cap0 && p < cap1;
            const float want = captured ? renderedAt(e, 0, p) : inputAt(tl, 0, p);
            bad += bitEqual(got, want) ? 0 : 1;
            if (captured && p >= notes[0].range.start && p < notes[0].range.end)
                processedDiffers += std::fabs(got - inputAt(tl, 0, p)) > 1.0e-4f ? 1 : 0;
        }
        INFO("block " << block);
        CHECK(bad == 0);
        CHECK(processedDiffers > 1000); // the edit is audible: the output is the render, not the input
    }
    const int64_t at = notes[0].range.start + 77;
    const Planar jump = play(e, tl, at, at + 1000, 1000);
    int64_t bad = 0;
    for (int64_t i = 0; i < 1000; ++i)
        bad += bitEqual(jump[0][static_cast<size_t>(i)], renderedAt(e, 0, at + i)) ? 0 : 1;
    CHECK(bad == 0);

    // A/B: the original is the live input; stopped transport: pass-through
    e.core().setAuditionOriginal(true);
    const Planar ab = play(e, tl, cap0, cap0 + 4096, 512);
    e.core().setAuditionOriginal(false);
    for (int64_t i = 0; i < 4096; ++i)
        REQUIRE(bitEqual(ab[0][static_cast<size_t>(i)], inputAt(tl, 0, cap0 + i)));
    std::vector<float> stopped(512, 0.25f);
    float* io[1] = {stopped.data()};
    e.process(io, 1, 512, CaptureTransport{false, true, notes[0].range.start}, true);
    CHECK(std::all_of(stopped.begin(), stopped.end(), [](float v) { return v == 0.25f; }));
}

TEST_CASE("capture_persistence_roundtrip: edits + capture refs restored; a missing file keeps the edits", "[capture]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    std::vector<uint8_t> state;
    std::array<uint8_t, 16> key{};
    std::vector<IntervalSet::Interval> spans;
    SampleRange edited{};
    {
        CaptureEngine a(testConfig(dir.path));
        a.prepare(kSr, 512, 1);
        play(a, tl, sec(0.1), len, 512);
        REQUIRE(a.waitUntilSettled(kWait));
        const auto notes = a.core().notesFor(CaptureEngine::kModId);
        REQUIRE_FALSE(notes.empty());
        edited = notes[0].range;
        REQUIRE(a.core().applyEdit(CaptureEngine::kModId, setNote(edited, -100.0f)) != 0);
        state = a.getState();
        key = a.sessionKey();
        spans = spansOf(a);
    }
    // the host blob carries references and edits, never audio
    CHECK(state.size() < 4096);
    REQUIRE(std::filesystem::exists(dir.path / sessionKeyHex(key) / CaptureStore::kFileName));

    SECTION("reload: processed playback without playing the track again")
    {
        CaptureEngine b(testConfig(dir.path));
        b.prepare(kSr, 512, 1);
        const RestoreReport rep = b.setState(state.data(), state.size());
        REQUIRE(rep.applied);
        REQUIRE(b.waitUntilLoaded(kWait)); // the file is opened / verified off the calling thread
        CHECK(b.sessionKey() == key);
        CHECK(spansOf(b) == spans);
        CHECK_FALSE(b.status().filesMissing);
        const auto edits = b.core().editSnapshot(CaptureEngine::kModId).noteEdits;
        REQUIRE(edits.size() == 1);
        CHECK(edits[0].anchor == edited);
        REQUIRE(b.waitUntilSettled(kWait));
        REQUIRE(b.core().waitForRender(*b.handle(), 0, len, kWait));
        CHECK(b.playableSpans().intervals() == spans);
        const Planar out = play(b, tl, edited.start, edited.end, 512);
        int64_t bad = 0;
        for (int64_t p = edited.start; p < edited.end; ++p)
            bad += bitEqual(out[0][static_cast<size_t>(p - edited.start)], renderedAt(b, 0, p)) ? 0 : 1;
        CHECK(bad == 0);
        // and it saves the same references again
        CaptureManifest m;
        REQUIRE(CaptureManifest::decode(b.core().sessionBlob(), m));
        CHECK(m.coverage.intervals() == spans);
    }

    SECTION("missing capture file: recovery offer (re-capture on play), edits kept, never a crash")
    {
        std::filesystem::remove(dir.path / sessionKeyHex(key) / CaptureStore::kFileName);
        CaptureEngine c(testConfig(dir.path));
        c.prepare(kSr, 512, 1);
        const RestoreReport rep = c.setState(state.data(), state.size());
        REQUIRE(rep.applied);
        REQUIRE(c.waitUntilLoaded(kWait));
        const CaptureStatus st = c.status();
        CHECK(st.filesMissing);
        CHECK_FALSE(st.captured);
        CHECK(c.core().editSnapshot(CaptureEngine::kModId).noteEdits.size() == 1);
        // a save meanwhile keeps the references (the user may restore the files)
        const std::vector<uint8_t> again = c.getState();
        CaptureEngine probe(testConfig(dir.path / "probe"));
        REQUIRE(probe.setState(again.data(), again.size()).applied);
        REQUIRE(probe.waitUntilLoaded(kWait));
        CHECK(probe.status().filesMissing);
        CHECK(probe.core().editSnapshot(CaptureEngine::kModId).noteEdits.size() == 1);
        // playing re-captures; the edits apply again
        play(c, tl, sec(0.1), len, 512);
        REQUIRE(c.waitUntilSettled(kWait));
        CHECK_FALSE(c.status().filesMissing);
        CHECK(spansOf(c) == spans);
        CHECK(c.core().editSnapshot(CaptureEngine::kModId).noteEdits.size() == 1);
    }

    SECTION("a second instance restoring the same state forks the session (never two writers on one file)")
    {
        CaptureEngine b(testConfig(dir.path));
        REQUIRE(b.setState(state.data(), state.size()).applied);
        REQUIRE(b.waitUntilLoaded(kWait));
        CaptureEngine c(testConfig(dir.path));
        REQUIRE(c.setState(state.data(), state.size()).applied);
        REQUIRE(c.waitUntilLoaded(kWait));
        CHECK(b.sessionKey() == key);
        CHECK(c.sessionKey() != key);
        CHECK(c.status().forked);
        CHECK(spansOf(c) == spans);
        CHECK(c.core().editSnapshot(CaptureEngine::kModId).noteEdits.size() == 1);
        REQUIRE(c.waitUntilSettled(kWait));
    }

    SECTION("a corrupt blob keeps the live session")
    {
        CaptureEngine b(testConfig(dir.path));
        b.prepare(kSr, 512, 1);
        play(b, tl, sec(0.1), sec(1.0), 512);
        REQUIRE(b.waitUntilSettled(kWait));
        std::vector<uint8_t> bad = state;
        bad[bad.size() / 2] ^= 0x5A;
        const RestoreReport rep = b.setState(bad.data(), bad.size());
        CHECK_FALSE(rep.applied);
        CHECK(spansOf(b) == std::vector<IntervalSet::Interval>{{sec(0.1), sec(1.0)}});
        REQUIRE(b.waitUntilSettled(kWait));
    }
}

TEST_CASE("capture_offline_bounce_waits: an offline block waits for pending analysis and renders", "[capture]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    std::atomic<int> renders{0};
    auto cfg = testConfig(dir.path);
    cfg.renderOverride = [&](const RenderJobInputs& in, const RenderRegion& r, AudioBuffer& out) {
        std::this_thread::sleep_for(150ms); // still pending when the bounce asks
        const AudioBuffer& a = *in.source->audio;
        float cents = 0.0f;
        for (const auto& k : in.pitch.cents)
            cents = std::max(cents, k.second);
        const float g = 1.0f + cents / 1000.0f;
        out.sampleRate = a.sampleRate;
        out.channels = a.channels;
        out.data.assign(a.data.size(), {});
        for (size_t c = 0; c < a.data.size(); ++c)
        {
            out.data[c].assign(a.data[c].begin() + r.start, a.data[c].begin() + r.end);
            for (auto& v : out.data[c])
                v *= g;
        }
        renders.fetch_add(1);
    };

    std::vector<uint8_t> state;
    SampleRange edited{};
    {
        CaptureEngine a(cfg);
        a.prepare(kSr, 512, 1);
        play(a, tl, 0, len, 512);
        REQUIRE(a.waitUntilSettled(kWait));
        const auto notes = a.core().notesFor(CaptureEngine::kModId);
        REQUIRE_FALSE(notes.empty());
        edited = notes[0].range;

        // an edit, then an immediate offline bounce: it must contain the edit (render still pending)
        REQUIRE(a.core().applyEdit(CaptureEngine::kModId, setNote(edited, 500.0f)) != 0);
        REQUIRE(a.core().renderPending(CaptureEngine::kModId));
        const Planar out = play(a, tl, edited.start, edited.end, 512, false);
        int64_t notProcessed = 0;
        for (int64_t p = edited.start + sec(0.02); p < edited.end - sec(0.02); ++p)
        {
            const float in = inputAt(tl, 0, p);
            notProcessed += std::fabs(out[0][static_cast<size_t>(p - edited.start)] - 1.5f * in) <= 1.0e-6f ? 0 : 1;
        }
        CHECK(notProcessed == 0);
        CHECK(a.core().offlineRenderFailures() == 0);
        state = a.getState();
    }

    // a reopened project bounced before anything was analysed: the bounce waits for the restored
    // capture to be read + analysed + rendered instead of passing the unprocessed input through
    CaptureEngine b(cfg);
    b.prepare(kSr, 512, 1);
    REQUIRE(b.setState(state.data(), state.size()).applied);
    const Planar out = play(b, tl, edited.start, edited.end, 512, false);
    int64_t notProcessed = 0;
    for (int64_t p = edited.start + sec(0.02); p < edited.end - sec(0.02); ++p)
        notProcessed += std::fabs(out[0][static_cast<size_t>(p - edited.start)] - 1.5f * inputAt(tl, 0, p)) <= 1.0e-6f ? 0 : 1;
    CHECK(notProcessed == 0);
    CHECK(b.core().offlineRenderFailures() == 0);
    CHECK(renders.load() > 0);
}

TEST_CASE("capture_store_and_manifest_basics", "[capture]")
{
    IntervalSet s;
    s.add(10, 20);
    s.add(30, 40);
    s.add(20, 30); // touching: merges
    CHECK(s.intervals() == std::vector<IntervalSet::Interval>{{10, 40}});
    s.subtract(15, 25);
    CHECK(s.intervals() == std::vector<IntervalSet::Interval>{{10, 15}, {25, 40}});
    CHECK(s.contains(26, 40));
    CHECK_FALSE(s.contains(14, 26));
    CHECK(s.overlaps(14, 16));
    CHECK_FALSE(s.overlaps(15, 25));
    CHECK(s.total() == 20);

    CaptureManifest m;
    m.sampleRate = 44100.0;
    m.channels = 2;
    m.coverage = s;
    CaptureManifest r;
    REQUIRE(CaptureManifest::decode(m.encode(), r));
    CHECK(r.sampleRate == 44100.0);
    CHECK(r.channels == 2);
    CHECK(r.coverage == s);
    auto bytes = m.encode();
    bytes.pop_back();
    CHECK_FALSE(CaptureManifest::decode(bytes, r));

    TempDir dir;
    CaptureStore st;
    REQUIRE(st.create(dir.path, 48000.0, 2) == CaptureStore::OpenResult::Ok);
    CaptureStore other;
    CHECK(other.open(dir.path) == CaptureStore::OpenResult::Locked); // one writer per session
    std::vector<float> mono(100);
    for (int i = 0; i < 100; ++i)
        mono[static_cast<size_t>(i)] = static_cast<float>(i) * 0.01f;
    const float* in[1] = {mono.data()};
    REQUIRE(st.write(1000, in, 1, 100)); // mono feeds both channels; frames before 1000 are a hole
    std::vector<float> l(200), rr(200);
    float* out[2] = {l.data(), rr.data()};
    REQUIRE(st.read(950, 200, out, 2));
    CHECK(l[49] == 0.0f);
    CHECK(l[50] == 0.0f);
    CHECK(l[51] == 0.01f);
    CHECK(rr[149] == mono[99]);
    CHECK(l[150] == 0.0f); // past the end
    st.close();
    CaptureStore again;
    REQUIRE(again.open(dir.path, 48000.0, 2) == CaptureStore::OpenResult::Ok);
    CHECK(again.frames() == 1100);
    again.close();
    CHECK(again.open(dir.path, 44100.0, 2) == CaptureStore::OpenResult::Invalid);
    CHECK(again.open(dir.path / "nowhere") == CaptureStore::OpenResult::Missing);

    // manifest v2 carries the origin and fingerprints; v1 still decodes (origin 0, no fingerprints)
    m.origin = 4800;
    m.chunkFrames = 1024;
    m.fingerprints = {{0, 0x1234}, {3, 0x5678}};
    REQUIRE(CaptureManifest::decode(m.encode(), r));
    CHECK(r.origin == 4800);
    CHECK(r.chunkFrames == 1024);
    CHECK(r.fingerprints == m.fingerprints);
    std::vector<uint8_t> v1 = m.encode();
    v1.resize(36 + 16 * s.intervals().size());
    v1[4] = 1;
    REQUIRE(CaptureManifest::decode(v1, r));
    CHECK(r.coverage == s);
    CHECK(r.origin == 0);
    CHECK(r.fingerprints.empty());
}

// ---------------------------------------------------------------------------------------------
// Fix round 1

namespace
{
/// The second phrase re-recorded a fourth higher (the "real change" of the tolerance test).
struct ChangedTrack
{
    int64_t c0 = sec(1.3), c1 = sec(2.4);
    std::shared_ptr<const AudioBuffer> alt = phrase(kSr, 349.0, 523.0);
    float operator()(int, int64_t p, float v) const
    {
        return p >= c0 && p < c1 && p - c0 < static_cast<int64_t>(alt->frames()) ? alt->data[0][static_cast<size_t>(p - c0)] : v;
    }
    // the two re-sung vowels (timeline): the silences around them are the same audio
    int64_t vowel1a() const { return c0 + sec(0.13); }
    int64_t vowel1b() const { return c0 + sec(0.47); }
    int64_t vowel2a() const { return c0 + sec(0.63); }
    int64_t vowel2b() const { return c0 + sec(0.97); }
};

/// Bit-mismatches between the pass output and the live input over [a, b) (`from`: pass start).
int64_t liveMismatches(const Planar& out, int64_t from, int64_t a, int64_t b, const std::function<float(int64_t)>& live)
{
    int64_t bad = 0;
    for (int64_t p = a; p < b; ++p)
        bad += bitEqual(out[0][static_cast<size_t>(p - from)], live(p)) ? 0 : 1;
    return bad;
}
} // namespace

TEST_CASE("capture_changed_track_plays_live_input_on_the_same_pass: never the stale render (realtime and offline)", "[capture][fix1]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    auto cfg = testConfig(dir.path);
    cfg.idleRefreshSeconds = 1.0e6; // no re-analysis during the pass: the stale render stays available
    const ChangedTrack chg;
    const auto liveAt = [&](int64_t p) { return chg(0, p, inputAt(tl, 0, p)); };

    for (const bool realtime : {true, false})
    {
        INFO((realtime ? "realtime" : "offline"));
        TempDir sub;
        cfg.capturesRoot = sub.path;
        CaptureEngine e(cfg);
        e.prepare(kSr, 512, 1);
        play(e, tl, 0, len, 512);
        REQUIRE(e.waitUntilCaptured(kWait));
        e.requestReanalysis();
        REQUIRE(e.waitUntilSettled(kWait));
        const auto notes = e.core().notesFor(CaptureEngine::kModId);
        REQUIRE(notes.size() >= 2);
        // edits on both phrases: the unchanged one must still play processed, the changed one never stale
        REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes[0].range, 300.0f)) != 0);
        REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes.back().range, 300.0f)) != 0);
        REQUIRE(e.core().waitForRender(*e.handle(), 0, len, kWait));
        REQUIRE(notes.back().range.start >= chg.c0);

        // the very pass on which the track changed
        const Planar out = play(e, tl, 0, len, 512, realtime, true, chg);
        CHECK(liveMismatches(out, 0, chg.vowel1a(), chg.vowel1b(), liveAt) == 0);
        CHECK(liveMismatches(out, 0, chg.vowel2a(), chg.vowel2b(), liveAt) == 0);
        CHECK(e.status().liveOverrides > 0);
        // the unchanged phrase still plays the render (the edit is audible)
        int64_t bad = 0, processed = 0;
        for (int64_t p = notes[0].range.start; p < notes[0].range.end; ++p)
        {
            bad += bitEqual(out[0][static_cast<size_t>(p)], renderedAt(e, 0, p)) ? 0 : 1;
            processed += std::fabs(out[0][static_cast<size_t>(p)] - inputAt(tl, 0, p)) > 1.0e-4f ? 1 : 0;
        }
        CHECK(bad == 0);
        CHECK(processed > 1000);
        REQUIRE(e.waitUntilCaptured(kWait));
        CHECK(e.status().changes > 0);
    }
}

TEST_CASE("capture_fifo_sized_in_frames: small host blocks after a large prepare never drop", "[capture][fix1]")
{
    // Logic prepares with a large maximum block but processes live tracks in 32-128-frame slices.
    TempDir dir;
    CaptureEngine e(testConfig(dir.path));
    e.prepare(kSr, 4096, 1);
    std::vector<float> buf(128);
    float* io[1] = {buf.data()};
    e.pauseWorkerForTest(true); // the worker stalls (e.g. a slow disk) for 4 s of audio
    for (int64_t p = 0; p < sec(4.0); p += 128)
    {
        for (int i = 0; i < 128; ++i)
            buf[static_cast<size_t>(i)] = 0.25f * std::sin(static_cast<float>(p + i) * 0.01f);
        e.process(io, 1, 128, CaptureTransport{true, true, p}, true);
    }
    e.pauseWorkerForTest(false);
    e.process(io, 1, 64, CaptureTransport{false, true, sec(4.0)}, true);
    CHECK(e.status().droppedBlocks == 0);
    REQUIRE(e.waitUntilCaptured(kWait));
    CHECK(spansOf(e) == std::vector<IntervalSet::Interval>{{0, sec(4.0)}});
}

TEST_CASE("capture_change_guard: decaying upstream state after a locate never re-captures; a sustained change does", "[capture][fix1]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    auto cfg = testConfig(dir.path);
    cfg.idleRefreshSeconds = 1.0e6;
    CaptureEngine e(cfg);
    e.prepare(kSr, 256, 1);
    play(e, tl, 0, len, 256);
    REQUIRE(e.waitUntilCaptured(kWait));
    e.requestReanalysis();
    REQUIRE(e.waitUntilSettled(kWait));
    const uint64_t loads = e.core().sourceStatus(CaptureEngine::kSourceId).loads;
    const CaptureFile before = readCapture(e.captureDir() / CaptureStore::kFileName);

    SECTION("a compressor / reverb-style state difference that decays after a locate: no re-capture")
    {
        // Locate into the first phrase. The plug-in before HVDA starts from another state: a gain error of
        // k * exp(-t / tau) that falls below the change tolerance 0.6 s after the locate, i.e. 0.1 s past
        // the grace window (shorter than changePersistSeconds) and 0.6 s in all (longer than it).
        const int64_t L = sec(0.45);
        double ref2 = 0.0;
        for (int64_t p = sec(0.9); p < sec(1.1); ++p)
            ref2 += static_cast<double>(inputAt(tl, 0, p)) * inputAt(tl, 0, p);
        const double rms = std::sqrt(ref2 / static_cast<double>(sec(0.2)));
        REQUIRE(rms > 0.1); // the relative tolerance governs there
        const double tau = 0.1, k = static_cast<double>(cfg.toleranceRel) * std::exp(0.6 / tau);
        const auto tail = [&](int, int64_t p, float v) {
            const double t = static_cast<double>(p - L) / kSr;
            return static_cast<float>(v * (1.0 + k * std::exp(-t / tau)));
        };
        play(e, tl, L, len, 256, true, true, tail);
        REQUIRE(e.waitUntilCaptured(kWait));
        CHECK(e.status().changes == 0);
        for (const auto& s : e.status().spans)
            CHECK(s.state == SpanState::Ready);
        CHECK(readCapture(e.captureDir() / CaptureStore::kFileName).data == before.data);
        e.requestReanalysis();
        REQUIRE(e.waitUntilSettled(kWait));
        CHECK(e.core().sourceStatus(CaptureEngine::kSourceId).loads == loads);
        // and the float-noise twin after a locate stays quiet too
        std::mt19937 rng(11);
        std::uniform_real_distribution<float> noise(-2.0e-6f, 2.0e-6f);
        play(e, tl, sec(0.7), len, 256, true, true, [&](int, int64_t, float v) { return v + noise(rng); });
        REQUIRE(e.waitUntilCaptured(kWait));
        CHECK(e.status().changes == 0);
    }

    SECTION("a sustained change after a locate re-captures (past the grace window)")
    {
        const ChangedTrack chg;
        const int64_t L = chg.c0; // locate to where the new take begins
        play(e, tl, L, len, 256, true, true, chg);
        REQUIRE(e.waitUntilCaptured(kWait));
        CHECK(e.status().changes > 0);
        const CaptureFile after = readCapture(e.captureDir() / CaptureStore::kFileName);
        // the first vowel lies inside the grace window: kept; the second is re-captured bit for bit
        int64_t kept = 0, recaptured = 0;
        for (int64_t f = chg.vowel1a(); f < chg.vowel1b(); ++f)
            kept += bitEqual(after.at(0, f), before.at(0, f)) ? 0 : 1;
        for (int64_t f = chg.vowel2a(); f < chg.vowel2b(); ++f)
            recaptured += bitEqual(after.at(0, f), chg(0, f, 0.0f)) ? 0 : 1;
        CHECK(kept == 0);
        CHECK(recaptured == 0);
        CHECK_FALSE(e.playableSpans().overlaps(chg.vowel2a(), chg.vowel2b()));
    }
}

TEST_CASE("capture_shared_key_fingerprints: a restore trusts only the chunks whose content still matches", "[capture][fix1]")
{
    // Project Alternatives / Save As / a duplicated folder: two saved states share one session key, and the
    // other one re-captured part of the file since.
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    auto cfg = testConfig(dir.path);
    cfg.fingerprintChunkFrames = sec(0.5);
    std::vector<uint8_t> stateA;
    {
        CaptureEngine a(cfg);
        a.prepare(kSr, 512, 1);
        play(a, tl, 0, len, 512);
        REQUIRE(a.waitUntilSettled(kWait));
        const auto notes = a.core().notesFor(CaptureEngine::kModId);
        REQUIRE_FALSE(notes.empty());
        REQUIRE(a.core().applyEdit(CaptureEngine::kModId, setNote(notes[0].range, 100.0f)) != 0);
        stateA = a.getState();
    }
    CaptureManifest man;
    {
        CaptureEngine probe(cfg);
        REQUIRE(probe.setState(stateA.data(), stateA.size()).applied);
        REQUIRE(probe.waitUntilLoaded(kWait));
        REQUIRE(CaptureManifest::decode(probe.core().sessionBlob(), man));
    }
    CHECK(man.chunkFrames == sec(0.5));
    CHECK(man.fingerprints.size() == 5); // [0, 2.4 s) in 0.5 s chunks
    {
        // state B: the same key; the second phrase was re-recorded and re-captured into the shared file
        CaptureEngine b(cfg);
        b.prepare(kSr, 512, 1);
        REQUIRE(b.setState(stateA.data(), stateA.size()).applied);
        REQUIRE(b.waitUntilLoaded(kWait));
        play(b, tl, 0, len, 512, true, true, ChangedTrack{});
        REQUIRE(b.waitUntilSettled(kWait));
        REQUIRE(b.status().changes > 0);
        (void)b.getState();
    }
    // state A again: only the chunks B left untouched are valid; the rest is missing (edits kept)
    CaptureEngine a2(cfg);
    a2.prepare(kSr, 512, 1);
    REQUIRE(a2.setState(stateA.data(), stateA.size()).applied);
    REQUIRE(a2.waitUntilLoaded(kWait));
    const CaptureStatus st = a2.status();
    CHECK(st.filesMissing);
    CHECK(spansOf(a2) == std::vector<IntervalSet::Interval>{{0, sec(1.0)}}); // B rewrote from 1.4 s on
    CHECK(a2.core().editSnapshot(CaptureEngine::kModId).noteEdits.size() == 1);
    REQUIRE(a2.waitUntilSettled(kWait));
    // the next pass re-captures the missing chunks; the original audio is back in the file
    play(a2, tl, 0, len, 512);
    REQUIRE(a2.waitUntilSettled(kWait));
    CHECK_FALSE(a2.status().filesMissing);
    CHECK(spansOf(a2) == std::vector<IntervalSet::Interval>{{0, len}});
    const CaptureFile cf = readCapture(a2.captureDir() / CaptureStore::kFileName);
    int64_t bad = 0;
    for (int64_t f = 0; f < len; ++f)
        bad += bitEqual(cf.at(0, f), inputAt(tl, 0, f)) ? 0 : 1;
    CHECK(bad == 0);
    CHECK(a2.core().editSnapshot(CaptureEngine::kModId).noteEdits.size() == 1);
}

TEST_CASE("capture_restore_loads_off_the_calling_thread: fork by clone, loading state meanwhile", "[capture][fix1]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    auto cfg = testConfig(dir.path);
    CaptureEngine a(cfg);
    a.prepare(kSr, 512, 1);
    play(a, tl, sec(0.1), len, 512);
    REQUIRE(a.waitUntilSettled(kWait));
    const std::vector<uint8_t> state = a.getState(); // `a` keeps the session open: a restore must fork

    auto slow = cfg;
    slow.loadDelayForTest = 400ms;
    CaptureEngine b(slow);
    b.prepare(kSr, 512, 1);
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(b.setState(state.data(), state.size()).applied);
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(took < 300ms); // the file work is not on the calling (message) thread
    CHECK(b.loading());
    const CaptureStatus during = b.status(); // never blocks on the load
    CHECK(during.loading);
    CHECK_FALSE(during.filesMissing);
    CHECK_FALSE(during.captured);
    // a save meanwhile keeps the references
    CaptureManifest m;
    REQUIRE(CaptureManifest::decode(b.core().sessionBlob(), m));
    CHECK(m.coverage.intervals() == spansOf(a));

    REQUIRE(b.waitUntilLoaded(kWait));
    const CaptureStatus st = b.status();
    CHECK(st.forked);
    CHECK(b.sessionKey() != a.sessionKey());
    CHECK(spansOf(b) == spansOf(a));
    const CaptureFile fa = readCapture(a.captureDir() / CaptureStore::kFileName);
    const CaptureFile fb = readCapture(b.captureDir() / CaptureStore::kFileName);
    CHECK(fa.data == fb.data);
    REQUIRE(b.waitUntilSettled(kWait));
    // the fork is independent: b writes its own file
    play(b, tl, sec(0.1), len, 512, true, true, ChangedTrack{});
    REQUIRE(b.waitUntilSettled(kWait));
    CHECK(b.status().changes > 0);
    CHECK(readCapture(a.captureDir() / CaptureStore::kFileName).data == fa.data);
}

TEST_CASE("capture_timeline_window: a late project start gets an origin; playback outside the window is reported", "[capture][fix1]")
{
    TempDir dir;
    const AudioBuffer track = timelineTrack(1);
    // the song sits 10 s into the timeline (a project start offset); the capture window is 4 s
    AudioBuffer tl = track;
    tl.data[0].insert(tl.data[0].begin(), static_cast<size_t>(sec(10.0)), 0.0f);
    const int64_t T = sec(10.0), len = static_cast<int64_t>(track.frames());
    auto cfg = testConfig(dir.path);
    cfg.maxTimelineSeconds = 4.0;
    CaptureEngine e(cfg);
    e.prepare(kSr, 512, 1);
    play(e, tl, T, T + len, 512);
    REQUIRE(e.waitUntilSettled(kWait));
    CaptureStatus st = e.status();
    CHECK(st.timelineOrigin == sec(9.0)); // a quarter window before the first playback, whole seconds
    CHECK_FALSE(st.outOfRange);
    CHECK(spansOf(e) == std::vector<IntervalSet::Interval>{{T - sec(9.0), T - sec(9.0) + len}});

    // processed playback is aligned at the timeline positions
    const auto notes = e.core().notesFor(CaptureEngine::kModId);
    REQUIRE_FALSE(notes.empty());
    REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(notes[0].range, 200.0f)) != 0);
    REQUIRE(e.core().waitForRender(*e.handle(), 0, sec(4.0), kWait));
    const int64_t n0 = notes[0].range.start + sec(9.0), n1 = notes[0].range.end + sec(9.0);
    const Planar out = play(e, tl, n0, n1, 512);
    int64_t bad = 0, processed = 0;
    for (int64_t p = n0; p < n1; ++p)
    {
        bad += bitEqual(out[0][static_cast<size_t>(p - n0)], renderedAt(e, 0, p - sec(9.0))) ? 0 : 1;
        processed += std::fabs(out[0][static_cast<size_t>(p - n0)] - inputAt(tl, 0, p)) > 1.0e-4f ? 1 : 0;
    }
    CHECK(bad == 0);
    CHECK(processed > 1000);

    // playback past the window: nothing captured there, and the status says so
    AudioBuffer longer = tl;
    longer.data[0].resize(static_cast<size_t>(sec(14.0)), 0.1f);
    play(e, longer, sec(13.5), sec(13.9), 512);
    REQUIRE(e.waitUntilCaptured(kWait));
    st = e.status();
    CHECK(st.outOfRange);
    CHECK(st.outOfRangeAt == sec(13.5));
    CHECK(st.windowFrames == sec(4.0));
    CHECK(spansOf(e) == std::vector<IntervalSet::Interval>{{T - sec(9.0), T - sec(9.0) + len}});
    // back inside: the notice clears
    play(e, tl, T, T + sec(0.5), 512);
    REQUIRE(e.waitUntilCaptured(kWait));
    CHECK_FALSE(e.status().outOfRange);

    // the origin is saved with the references
    const std::vector<uint8_t> state = e.getState();
    CaptureEngine r(cfg);
    r.prepare(kSr, 512, 1);
    REQUIRE(r.setState(state.data(), state.size()).applied);
    REQUIRE(r.waitUntilLoaded(kWait));
    CHECK(r.status().timelineOrigin == sec(9.0));
}

// ---------------------------------------------------------------------------------------------
// Fix round 2

namespace
{
std::vector<char> fileBytes(const std::filesystem::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

size_t subdirCount(const std::filesystem::path& root)
{
    size_t n = 0;
    for (const auto& d : std::filesystem::directory_iterator(root))
        n += d.is_directory() ? 1 : 0;
    return n;
}
} // namespace

TEST_CASE("capture_pending_restore_never_writes_the_restored_file: blocks during a load are dropped", "[capture][fix2]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    auto cfg = testConfig(dir.path);
    std::vector<uint8_t> state;
    std::filesystem::path file;
    {
        CaptureEngine a(cfg);
        a.prepare(kSr, 512, 1);
        play(a, tl, 0, len, 512);
        REQUIRE(a.waitUntilSettled(kWait));
        state = a.getState();
        file = a.captureDir() / CaptureStore::kFileName;
    }
    const std::vector<char> orig = fileBytes(file);
    REQUIRE(orig.size() > 44);

    auto slow = cfg;
    slow.loadDelayForTest = 300ms;
    CaptureEngine b(slow);
    b.prepare(kSr, 512, 1);
    REQUIRE(b.setState(state.data(), state.size()).applied);
    std::this_thread::sleep_for(50ms); // the worker is inside the first load
    REQUIRE(b.setState(state.data(), state.size()).applied); // supersedes it (a host restoring twice)
    // the transport plays while the restore is still loading (another section of the timeline)
    AudioBuffer other = tl;
    for (auto& v : other.data[0])
        v = -v;
    play(b, other, 0, sec(1.0), 512);
    REQUIRE(b.waitUntilLoaded(kWait));
    REQUIRE(b.waitUntilCaptured(kWait));
    CHECK(fileBytes(file) == orig); // never truncated / re-created / written by the dropped blocks
    const CaptureStatus st = b.status();
    CHECK_FALSE(st.filesMissing);
    CHECK(st.changes == 0);
    CHECK(spansOf(b) == std::vector<IntervalSet::Interval>{{0, len}});
    REQUIRE(b.waitUntilSettled(kWait));
    CHECK(b.playableSpans().intervals() == std::vector<IntervalSet::Interval>{{0, len}});
}

TEST_CASE("capture_superseded_restore_leaves_no_orphan_fork", "[capture][fix2]")
{
    TempDir dir;
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    auto cfg = testConfig(dir.path);
    CaptureEngine a(cfg); // keeps the session open: every restore of its state forks
    a.prepare(kSr, 512, 1);
    play(a, tl, 0, len, 512);
    REQUIRE(a.waitUntilSettled(kWait));
    const std::vector<uint8_t> state = a.getState();
    REQUIRE(subdirCount(dir.path) == 1);

    auto slow = cfg;
    slow.loadDelayForTest = 300ms;
    CaptureEngine b(slow);
    REQUIRE(b.setState(state.data(), state.size()).applied);
    std::this_thread::sleep_for(50ms);
    REQUIRE(b.setState(state.data(), state.size()).applied);
    REQUIRE(b.waitUntilLoaded(kWait));
    CHECK(b.status().forked);
    CHECK(subdirCount(dir.path) == 2); // a's session and b's one fork; the superseded fork is gone
}

TEST_CASE("capture_crossfade_render_live_switch_has_no_click: deterministic offline", "[capture][fix2]")
{
    const AudioBuffer tl = timelineTrack(1);
    const int64_t len = static_cast<int64_t>(tl.frames());
    // the render is the capture times a gain (1.5 for the +500-cent edit): a big, known render/live gap
    const auto override = [](const RenderJobInputs& in, const RenderRegion& r, AudioBuffer& out) {
        const AudioBuffer& a = *in.source->audio;
        float cents = 0.0f;
        for (const auto& k : in.pitch.cents)
            cents = std::max(cents, k.second);
        const float g = 1.0f + cents / 1000.0f;
        out.sampleRate = a.sampleRate;
        out.channels = a.channels;
        out.data.assign(a.data.size(), {});
        for (size_t c = 0; c < a.data.size(); ++c)
        {
            out.data[c].assign(a.data[c].begin() + r.start, a.data[c].begin() + r.end);
            for (auto& v : out.data[c])
                v *= g;
        }
    };
    const auto maxJump = [](const std::vector<float>& x, int64_t a, int64_t b) {
        double m = 0.0;
        for (int64_t p = a + 1; p < b; ++p)
            m = std::max(m, static_cast<double>(std::fabs(x[static_cast<size_t>(p)] - x[static_cast<size_t>(p - 1)])));
        return m;
    };
    // One scenario: capture, edit the first note, then a pass on which the track changes (to a constant)
    // from a block boundary X inside that note: the output switches from the render to the live input.
    const auto scenario = [&](bool realtime, int64_t& X, std::vector<float>& renderRef) {
        TempDir dir;
        auto cfg = testConfig(dir.path);
        cfg.idleRefreshSeconds = 1.0e6;
        cfg.renderOverride = override;
        CaptureEngine e(cfg);
        e.prepare(kSr, 512, 1);
        play(e, tl, 0, len, 512);
        REQUIRE(e.waitUntilCaptured(kWait));
        e.requestReanalysis();
        REQUIRE(e.waitUntilSettled(kWait));
        const auto notes = e.core().notesFor(CaptureEngine::kModId);
        REQUIRE_FALSE(notes.empty());
        const SampleRange note = notes[0].range;
        REQUIRE(note.end - note.start > sec(0.2));
        REQUIRE(e.core().applyEdit(CaptureEngine::kModId, setNote(note, 500.0f)) != 0);
        REQUIRE(e.core().waitForRender(*e.handle(), 0, len, kWait));
        X = (note.start + (note.end - note.start) / 4) / 512 * 512;
        const int64_t Y = note.end;
        renderRef.assign(static_cast<size_t>(len), 0.0f);
        for (int64_t p = 0; p < len; ++p)
            renderRef[static_cast<size_t>(p)] = renderedAt(e, 0, p);
        const Planar out = play(e, tl, 0, len, 512, realtime, true, [&](int, int64_t p, float v) { return p >= X && p < Y ? 1.0f : v; });
        CHECK(e.status().liveOverrides > 0);
        return out[0];
    };

    for (const bool realtime : {true, false})
    {
        INFO((realtime ? "realtime" : "offline"));
        int64_t X = 0;
        std::vector<float> r;
        const std::vector<float> out = scenario(realtime, X, r);
        const int64_t w0 = X - 1024, w1 = X + 2048;
        // a hard switch would jump from the render (1.5 x the take) to 1.0 at X
        const double hard = std::fabs(r[static_cast<size_t>(X - 1)] - 1.0f);
        const double bound = 1.5 * maxJump(r, w0, w1) + 0.01; // the signals' own steps + the fade's slope
        REQUIRE(hard > 2.0 * bound);
        CHECK(maxJump(out, w0, w1) < bound);
        // before the switch: the render; once the fade is over: the live input, bit for bit
        for (int64_t p = w0; p < X; ++p)
            REQUIRE(bitEqual(out[static_cast<size_t>(p)], r[static_cast<size_t>(p)]));
        for (int64_t p = X + sec(0.01); p < w1; ++p)
            REQUIRE(out[static_cast<size_t>(p)] == 1.0f);
        if (!realtime)
        {
            // a bounce is deterministic: the same session bounced again gives the same samples
            int64_t X2 = 0;
            std::vector<float> r2;
            const std::vector<float> again = scenario(false, X2, r2);
            CHECK(X2 == X);
            CHECK(std::memcmp(again.data(), out.data(), out.size() * sizeof(float)) == 0);
        }
    }
}
