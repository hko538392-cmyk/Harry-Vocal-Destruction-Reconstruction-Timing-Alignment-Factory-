#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

#include <hvda/plugin/PeerRegistry.h>
#include <hvda/plugin/VocalSync.h>

#include <chrono>
#include <fstream>
#include <string>

// Vocal sync (auto-lead): the peer heartbeat's sync fields, reading captures read-only, the coordinator
// and the aligned layer. See docs/superpowers/specs/2026-12-09-auto-lead-design.md.

using namespace hvda;
using namespace hvda::plugin;
using hvda::test::TempDir;

namespace
{
PeerRecord sample()
{
    PeerRecord r;
    r.instanceId = "inst-1";
    r.pid = 42;
    r.trackName = "Lead \"Vox\"";
    r.sampleRate = 48000.0;
    r.ranges = {{0, 480000}};
    r.capturePath = "/tmp/x/capture.wav";
    r.heartbeat = 1000.5;
    r.trackKey = "0123456789abcdef0123456789abcdef";
    r.hasStats = true;
    r.stats.coverage = 0.61;
    r.stats.steadiness = 0.8;
    r.stats.levelDb = -17.5;
    r.stats.dryness = 0.9;
    r.stats.seconds = 123.4;
    r.stats.clipped = 0.001;
    r.believedLead = "feedface";
    r.choice = {true, "feedface", 1234.5};
    r.alignState = "failed";
    r.alignDetail = "the two captures do not look like the same performance";
    return r;
}
} // namespace

TEST_CASE("peer record: sync fields round trip", "[vocalsync][peer]")
{
    const PeerRecord a = sample();
    PeerRecord b;
    REQUIRE(PeerRegistry::decode(PeerRegistry::encode(a), b));
    CHECK(b.schema == 2);
    CHECK(b.trackKey == a.trackKey);
    REQUIRE(b.hasStats);
    CHECK(b.stats.coverage == 0.61);
    CHECK(b.stats.seconds == 123.4);
    CHECK(b.stats.levelDb == -17.5);
    CHECK(b.believedLead == "feedface");
    CHECK(b.choice.manual);
    CHECK(b.choice.key == "feedface");
    CHECK(b.choice.at == 1234.5);
    CHECK(b.alignState == "failed");
    CHECK(b.alignDetail == a.alignDetail);
    CHECK(b.trackName == a.trackName);
}

TEST_CASE("peer record: a heartbeat from an older build still decodes, without stats", "[vocalsync][peer]")
{
    const std::string old = "{\"instanceId\":\"old-1\",\"pid\":7,\"trackName\":\"Old\",\"trackColour\":0,\"sampleRate\":48000.0,"
                            "\"ranges\":[[0,100]],\"capturePath\":\"\",\"heartbeat\":50.000}\n";
    PeerRecord r;
    REQUIRE(PeerRegistry::decode(old, r));
    CHECK(r.schema == 1);
    CHECK_FALSE(r.hasStats);
    CHECK(r.trackKey.empty());
    CHECK_FALSE(r.choice.manual);
}

TEST_CASE("peer record: a future schema keeps the base fields and ignores the rest", "[vocalsync][peer][hostile]")
{
    std::string t = PeerRegistry::encode(sample());
    const auto pos = t.find("\"schema\":2");
    REQUIRE(pos != std::string::npos);
    t.replace(pos, 10, "\"schema\":3");
    PeerRecord r;
    REQUIRE(PeerRegistry::decode(t, r));
    CHECK(r.schema == 3);
    CHECK(r.instanceId == "inst-1");
    CHECK_FALSE(r.hasStats);
    CHECK(r.trackKey.empty());
}

TEST_CASE("peer record: wrong types, huge numbers and half-written text are rejected, never thrown", "[vocalsync][peer][hostile]")
{
    const std::string good = PeerRegistry::encode(sample());
    PeerRecord r;
    const std::string base = "{\"instanceId\":\"i1\",\"pid\":1,\"heartbeat\":5.0,\"schema\":2,";
    for (const char* extra : {"\"stats\":{\"coverage\":\"x\"}}", "\"choice\":{\"manual\":1}}", "\"align\":3}", "\"trackKey\":7}",
                              "\"stats\":[1]}"})
        CHECK_FALSE(PeerRegistry::decode(base + extra, r));
    // the same document with well-typed values decodes (the rejections above are about the types)
    REQUIRE(PeerRegistry::decode(base + "\"stats\":{\"coverage\":0.5},\"choice\":{\"manual\":true,\"key\":\"k\",\"at\":3},\"trackKey\":\"k\"}", r));
    // a half-written file (cut anywhere) never decodes to a usable record
    for (size_t cut = 1; cut + 1 < good.size(); cut += 7)
        CHECK_FALSE(PeerRegistry::decode(good.substr(0, cut), r));
    std::string huge = good;
    const auto c = huge.find("\"seconds\":");
    REQUIRE(c != std::string::npos);
    huge.replace(c, 10, "\"seconds\":1e30,\"x\":");
    CHECK_FALSE(PeerRegistry::decode(huge, r));
    // out-of-range stats are clamped, not trusted
    std::string wild = good;
    const auto d = wild.find("\"coverage\":0.6100");
    REQUIRE(d != std::string::npos);
    wild.replace(d, 17, "\"coverage\":7.0000");
    REQUIRE(PeerRegistry::decode(wild, r));
    CHECK(r.stats.coverage == 1.0);
}

// ---------------------------------------------------------------------------------------------
// capture reader, coordinator and aligned layer (two engines in one process, as two instances in a host)

#include <hvda/plugin/CaptureEngine.h>
#include <hvda/plugin/CaptureReader.h>
#include <hvda/plugin/CaptureStore.h>
#include <hvda/plugin/VocalSync.h>

#include "Phrase.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <thread>

#include <unistd.h>

using namespace std::chrono_literals;

namespace
{
constexpr double kSr = 24000.0;
constexpr auto kWait = 180000ms;

CaptureEngine::Config engineCfg(const std::filesystem::path& root)
{
    CaptureEngine::Config c;
    c.capturesRoot = root;
    c.confirmSeconds = 0.02;
    c.idleRefreshSeconds = 0.02;
    c.refreshSeconds = 1000.0;
    c.renderWorkers = 2;
    c.analysisWorkers = 1;
    c.offlineTimeout = kWait;
    return c;
}

/// One plug-in instance: engine + peer registry + vocal sync, driven the way the JUCE shell's timer does.
struct Instance
{
    std::unique_ptr<CaptureEngine> engine;
    std::unique_ptr<PeerRegistry> peers;
    std::unique_ptr<VocalSync> sync;

    Instance(const std::filesystem::path& root, const std::string& name, double settle = 0.05, double maxWindowSec = 0.0)
    {
        engine = std::make_unique<CaptureEngine>(engineCfg(root / ("cap-" + name)));
        engine->prepare(kSr, 512, 1);
        PeerRegistry::Config pc;
        pc.peersDir = root / "Peers";
        peers = std::make_unique<PeerRegistry>(std::move(pc));
        peers->setIdentity(name, 0);
        VocalSync::Config sc;
        sc.settleSeconds = settle;
        sc.fastSettleSeconds = settle;
        sc.retrySeconds = 0.2;
        if (maxWindowSec > 0.0)
            sc.maxWindowSec = maxWindowSec;
        sync = std::make_unique<VocalSync>(*engine, *peers, sc);
        sync->setTrackName(name);
    }

    void pump()
    {
        engine->tick();
        const CaptureStatus st = engine->status();
        std::vector<std::pair<int64_t, int64_t>> ranges;
        for (const auto& sp : st.spans)
            ranges.emplace_back(sp.start + st.timelineOrigin, sp.end + st.timelineOrigin);
        std::string path;
        if (st.captured && !st.captureDir.empty())
            path = (std::filesystem::path(st.captureDir) / CaptureStore::kFileName).string();
        peers->setCapture(st.sampleRate, std::move(ranges), path);
        peers->tick();
        sync->tick();
    }

    /// Plays the whole track through the engine (host blocks, realtime or offline) and returns the output.
    std::vector<float> play(const AudioBuffer& tl, bool realtime = true)
    {
        const int64_t n = static_cast<int64_t>(tl.frames());
        std::vector<float> out(static_cast<size_t>(n), 0.0f), io(512);
        float* p[1] = {io.data()};
        for (int64_t pos = 0; pos < n; pos += 512)
        {
            const int m = static_cast<int>(std::min<int64_t>(512, n - pos));
            std::copy(tl.data[0].begin() + pos, tl.data[0].begin() + pos + m, io.begin());
            engine->process(p, 1, m, CaptureTransport{true, true, pos}, realtime);
            std::copy(io.begin(), io.begin() + m, out.begin() + pos);
        }
        std::fill(io.begin(), io.end(), 0.0f);
        engine->process(p, 1, 64, CaptureTransport{false, true, n}, realtime);
        return out;
    }
};

bool pumpUntil(std::vector<Instance*> all, const std::function<bool()>& cond, std::chrono::milliseconds timeout = kWait)
{
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end)
    {
        for (Instance* i : all)
            i->pump();
        if (cond())
            return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

/// First time (seconds) after `from` where the 3 ms RMS envelope of x passes 20 % of its peak inside [from, from + win).
double onsetSec(const std::vector<float>& x, double from, double win)
{
    const int h = static_cast<int>(0.003 * kSr);
    const int64_t a = std::max<int64_t>(0, static_cast<int64_t>(from * kSr)), b = std::min<int64_t>(static_cast<int64_t>(x.size()) - h, static_cast<int64_t>((from + win) * kSr));
    std::vector<double> env;
    double peak = 0.0;
    for (int64_t i = a; i < b; i += h / 2)
    {
        double s = 0.0;
        for (int k = 0; k < h; ++k)
            s += static_cast<double>(x[static_cast<size_t>(i + k)]) * x[static_cast<size_t>(i + k)];
        env.push_back(std::sqrt(s / h));
        peak = std::max(peak, env.back());
    }
    if (peak < 0.02)
        return -1.0;
    for (size_t k = 0; k < env.size(); ++k)
        if (env[k] > 0.2 * peak)
            return (static_cast<double>(a) + static_cast<double>(k) * h / 2.0) / kSr;
    return -1.0;
}

struct Session
{
    std::vector<signals::Syllable> leadSyl, folSyl;
    AudioBuffer leadTl, folTl;
};

Session makeSession(double offsetSec, double stretch, double folGain = 0.6, double folNoise = 0.02, double sec = 12.0)
{
    Session s;
    s.leadSyl = signals::leadPhrase(sec);
    s.folSyl = signals::takeOf(s.leadSyl, offsetSec, stretch, 0.0, 1.02);
    s.leadTl = signals::renderPhrase(s.leadSyl, sec, kSr, 1.0);
    s.folTl = signals::renderPhrase(s.folSyl, sec + 1.0, kSr, folGain, folNoise);
    return s;
}

/// Median |onset error| (ms) of `out` against the lead's own audio for syllables that start inside both.
double medianOnsetErrorMs(const Session& s, const std::vector<float>& out, const std::vector<float>& leadOut, double win = 0.25)
{
    std::vector<double> errs;
    for (const auto& y : s.leadSyl)
    {
        if (y.onset < 0.5 || y.onset + y.dur > 11.0)
            continue;
        const double tl = onsetSec(leadOut, y.onset - 0.06, 0.25), tf = onsetSec(out, y.onset - 0.06, win);
        if (tl < 0.0 || tf < 0.0)
            continue;
        errs.push_back(std::fabs(tf - tl) * 1000.0);
    }
    if (errs.empty())
        return 1e9;
    std::sort(errs.begin(), errs.end());
    return errs[errs.size() / 2];
}
} // namespace

TEST_CASE("capture reader: reads another instance's capture read-only, tolerates the hostile cases", "[vocalsync][reader]")
{
    TempDir dir;
    CaptureStore store;
    REQUIRE(store.create(dir.path, 48000.0, 2) == CaptureStore::OpenResult::Ok);
    std::vector<float> l(1000), r(1000);
    for (int i = 0; i < 1000; ++i)
    {
        l[static_cast<size_t>(i)] = static_cast<float>(i) / 1000.0f;
        r[static_cast<size_t>(i)] = 0.0f;
    }
    const float* in[2] = {l.data(), r.data()};
    REQUIRE(store.write(100, in, 2, 1000)); // frames 0..99 are a hole
    const auto path = dir.path / CaptureStore::kFileName;

    std::vector<float> out;
    auto rr = readCaptureMono(path, 100, 1000, out); // the store still holds its exclusive lock
    REQUIRE(rr.ok);
    CHECK(rr.channels == 2);
    CHECK(rr.fileFrames == 1100);
    CHECK(out.size() == 1000);
    CHECK(out[500] == 0.25f); // mean of 0.5 and 0
    // beyond the end and before the data: zeros, not an error
    rr = readCaptureMono(path, 1000, 500, out);
    REQUIRE(rr.ok);
    CHECK(out[400] == 0.0f);
    rr = readCaptureMono(path, 0, 50, out);
    REQUIRE(rr.ok);
    CHECK(out[10] == 0.0f);

    // hostile: wrong name, relative path, missing, not a WAV, truncated header, truncated data
    CHECK_FALSE(readCaptureMono(dir.path / "other.wav", 0, 10, out).ok);
    CHECK_FALSE(readCaptureMono("capture.wav", 0, 10, out).ok);
    CHECK_FALSE(readCaptureMono(dir.path / "nope" / "capture.wav", 0, 10, out).ok);
    CHECK_FALSE(readCaptureMono(path, -1, 10, out).ok);
    CHECK_FALSE(readCaptureMono(path, 0, int64_t{1} << 40, out).ok);
    {
        TempDir d2;
        std::filesystem::create_directories(d2.path);
        { std::ofstream f(d2.path / "capture.wav", std::ios::binary); f << "not a wav file at all, just text, long enough to pass the length check........."; }
        const auto bad = readCaptureMono(d2.path / "capture.wav", 0, 10, out);
        CHECK_FALSE(bad.ok);
        CHECK_FALSE(bad.error.empty());
        // half-written: header valid, data cut short -> the read is clamped, still ok (zeros past the cut)
        std::filesystem::copy_file(path, d2.path / "cut" , std::filesystem::copy_options::overwrite_existing);
        std::filesystem::create_directories(d2.path / "c2");
        std::filesystem::copy_file(path, d2.path / "c2" / "capture.wav");
        REQUIRE(::truncate((d2.path / "c2" / "capture.wav").c_str(), 44 + 200 * 8) == 0);
        rr = readCaptureMono(d2.path / "c2" / "capture.wav", 100, 300, out);
        REQUIRE(rr.ok);
        CHECK(rr.fileFrames == 200);
        CHECK(out[250] == 0.0f);
        REQUIRE(::truncate((d2.path / "c2" / "capture.wav").c_str(), 20) == 0);
        CHECK_FALSE(readCaptureMono(d2.path / "c2" / "capture.wav", 0, 10, out).ok);
    }
}

TEST_CASE("capture reader: confined to a root, and a link named capture.wav is not followed", "[vocalsync][reader][hostile]")
{
    TempDir dir, elsewhere;
    CaptureStore store;
    REQUIRE(store.create(dir.path, 48000.0, 1) == CaptureStore::OpenResult::Ok);
    std::vector<float> l(500, 0.5f);
    const float* in[1] = {l.data()};
    REQUIRE(store.write(0, in, 1, 500));
    const auto path = dir.path / CaptureStore::kFileName;
    std::vector<float> out;

    // inside the root: fine (the root may be given with the capture's folder as a sub-folder)
    CHECK(readCaptureMono(path, 0, 100, out, dir.path.parent_path()).ok);
    CHECK(readCaptureMono(path, 0, 100, out, dir.path).ok);
    // outside the root: refused, with a reason
    const auto bad = readCaptureMono(path, 0, 100, out, elsewhere.path);
    CHECK_FALSE(bad.ok);
    CHECK(bad.error.find("outside") != std::string::npos);
    // a path that climbs out with .. is resolved first, so it cannot sneak past
    CHECK_FALSE(readCaptureMono(elsewhere.path / ".." / dir.path.filename() / CaptureStore::kFileName, 0, 100, out, elsewhere.path).ok);
    // a symbolic link named capture.wav is never followed, even inside the root
    std::filesystem::create_directories(elsewhere.path / "link");
    std::filesystem::create_symlink(path, elsewhere.path / "link" / CaptureStore::kFileName);
    CHECK_FALSE(readCaptureMono(elsewhere.path / "link" / CaptureStore::kFileName, 0, 100, out).ok);
    CHECK_FALSE(readCaptureMono(elsewhere.path / "link" / CaptureStore::kFileName, 0, 100, out, elsewhere.path).ok);
}

TEST_CASE("vocal sync: a follower is aligned to the lead and plays in time", "[vocalsync][integration]")
{
    TempDir dir;
    const Session s = makeSession(0.35, 1.012);
    Instance lead(dir.path, "Lead"), dbl(dir.path, "Dbl");
    SyncSettings st;
    st.tightness = 1.0;
    st.feel = 0.0;
    dbl.sync->setSettings(st);
    lead.sync->setSettings(st);

    // before anything is captured: honest states
    lead.pump();
    CHECK(lead.sync->status().state == SyncState::NothingCaptured);

    lead.play(s.leadTl);
    dbl.play(s.folTl);
    REQUIRE(lead.engine->waitUntilSettled(kWait));
    REQUIRE(dbl.engine->waitUntilSettled(kWait));
    REQUIRE(pumpUntil({&lead, &dbl}, [&] { return dbl.sync->status().state == SyncState::Aligned; }));

    const SyncStatus ds = dbl.sync->status();
    CHECK(ds.leadName == "Lead");
    CHECK_FALSE(ds.leadIsManual);
    CHECK(ds.line().find("Aligned to Lead") == 0);
    REQUIRE(pumpUntil({&lead, &dbl}, [&] { return lead.sync->status().state == SyncState::IsLead; }, 10000ms));
    CHECK(lead.engine->alignedLayer() == nullptr); // the lead is never aligned
    REQUIRE(dbl.engine->alignedLayer() != nullptr);

    // what the follower plays now lines up with what the lead plays
    const std::vector<float> leadOut = lead.play(s.leadTl, false);
    const std::vector<float> folOut = dbl.play(s.folTl, false);
    const double err = medianOnsetErrorMs(s, folOut, leadOut);
    INFO("median onset error " << err << " ms");
    CHECK(err < 15.0);
    // and it really was out of time before (the take's syllables start 0.35 s + 1.2 % later)
    CHECK(s.folSyl[3].onset - s.leadSyl[3].onset > 0.3);
    // the aligned output is not the input: the follower's audio really moved
    int64_t differing = 0;
    for (size_t i = 0; i < folOut.size() && i < s.folTl.data[0].size(); ++i)
        differing += folOut[i] != s.folTl.data[0][i] ? 1 : 0;
    CHECK(differing > static_cast<int64_t>(folOut.size() / 4));
}

TEST_CASE("vocal sync: Tightness moves the result; a vocal already in time is left alone", "[vocalsync][integration]")
{
    TempDir dir;
    const Session s = makeSession(0.30, 1.0);
    Instance lead(dir.path, "Lead"), dbl(dir.path, "Dbl");
    SyncSettings st;
    st.tightness = 1.0;
    st.feel = 0.0;
    dbl.sync->setSettings(st);
    lead.play(s.leadTl);
    dbl.play(s.folTl);
    REQUIRE(lead.engine->waitUntilSettled(kWait));
    REQUIRE(dbl.engine->waitUntilSettled(kWait));
    REQUIRE(pumpUntil({&lead, &dbl}, [&] { return dbl.sync->status().state == SyncState::Aligned; }));
    const std::vector<float> leadOut = lead.play(s.leadTl, false);
    const double tight = medianOnsetErrorMs(s, dbl.play(s.folTl, false), leadOut);
    st.tightness = 0.5;
    dbl.sync->setSettings(st);
    REQUIRE(pumpUntil({&lead, &dbl}, [&] { return dbl.sync->status().state == SyncState::Aligned && dbl.sync->waitUntilIdle(100ms); }));
    const double half = medianOnsetErrorMs(s, dbl.play(s.folTl, false), leadOut);
    INFO("tight " << tight << " ms, half " << half << " ms");
    CHECK(tight < 15.0);
    CHECK(half > 100.0); // about half of the 300 ms is left
    CHECK(half < 200.0);
    st.enabled = false;
    dbl.sync->setSettings(st);
    REQUIRE(pumpUntil({&lead, &dbl}, [&] { return dbl.sync->status().state == SyncState::Disabled; }, 10000ms));
    CHECK(dbl.engine->alignedLayer() == nullptr);

    // a copy of the lead (already in time, other level / noise) is not touched
    TempDir dir2;
    const Session t = makeSession(0.0, 1.0, 0.7, 0.01);
    Instance lead2(dir2.path, "Lead"), same(dir2.path, "Same");
    lead2.play(t.leadTl);
    same.play(t.folTl);
    REQUIRE(lead2.engine->waitUntilSettled(kWait));
    REQUIRE(same.engine->waitUntilSettled(kWait));
    REQUIRE(pumpUntil({&lead2, &same}, [&] { return same.sync->status().state == SyncState::InTime || lead2.sync->status().state == SyncState::InTime; }));
    CHECK(same.engine->alignedLayer() == nullptr);
    CHECK(lead2.engine->alignedLayer() == nullptr);
}

TEST_CASE("vocal sync: a re-taken lead over the same ranges is re-estimated, never answered from the cache", "[vocalsync][integration]")
{
    TempDir dir;
    const Session s = makeSession(0.35, 1.0);
    Instance lead(dir.path, "Lead"), dbl(dir.path, "Dbl");
    SyncSettings st;
    st.tightness = 1.0;
    st.feel = 0.0;
    dbl.sync->setSettings(st);
    lead.play(s.leadTl);
    dbl.play(s.folTl);
    REQUIRE(lead.engine->waitUntilSettled(kWait));
    REQUIRE(dbl.engine->waitUntilSettled(kWait));
    REQUIRE(pumpUntil({&lead, &dbl}, [&] { return dbl.sync->status().state == SyncState::Aligned; }));
    pumpUntil({&lead, &dbl}, [] { return false; }, 1500ms); // let the ranges and the state settle: nothing moves from here on
    REQUIRE(dbl.sync->waitUntilIdle(10000ms));
    REQUIRE(dbl.sync->status().state == SyncState::Aligned);

    // the lead's capture is rewritten in place with another take (same ranges, same path, same size)
    const auto syl2 = signals::takeOf(s.leadSyl, 0.12, 1.0, 0.0, 1.0);
    const AudioBuffer take2 = signals::renderPhrase(syl2, 12.0, kSr, 1.0);
    const std::filesystem::path file = std::filesystem::path(lead.engine->status().captureDir) / CaptureStore::kFileName;
    const int64_t frames = (static_cast<int64_t>(std::filesystem::file_size(file)) - 44) / 4;
    REQUIRE(frames > 0);
    {
        std::this_thread::sleep_for(1100ms); // file times may be coarse
        std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
        REQUIRE(f.good());
        f.seekp(44);
        const int64_t m = std::min<int64_t>(frames, static_cast<int64_t>(take2.data[0].size()));
        f.write(reinterpret_cast<const char*>(take2.data[0].data()), static_cast<std::streamsize>(m * 4));
        REQUIRE(f.good());
    }
    // a Tightness change asks for a new render; the estimate underneath must follow the new lead audio
    st.tightness = 0.999;
    dbl.sync->setSettings(st);
    REQUIRE(pumpUntil({&lead, &dbl}, [&] { return dbl.sync->status().state == SyncState::Aligned && dbl.sync->waitUntilIdle(100ms); }));
    const double err = medianOnsetErrorMs(s, dbl.play(s.folTl, false), take2.data[0]);
    INFO("onset error against the re-taken lead " << err << " ms");
    CHECK(err < 15.0);
}

TEST_CASE("vocal sync: an overlap longer than the cap fails once, says why, and is not retried", "[vocalsync][integration]")
{
    TempDir dir;
    const Session s = makeSession(0.35, 1.0);
    Instance lead(dir.path, "Lead"), dbl(dir.path, "Dbl", 0.05, 3.0); // 12 s of overlap against a 3 s cap
    lead.play(s.leadTl);
    dbl.play(s.folTl);
    REQUIRE(lead.engine->waitUntilSettled(kWait));
    REQUIRE(dbl.engine->waitUntilSettled(kWait));
    REQUIRE(pumpUntil({&lead, &dbl}, [&] { return dbl.sync->status().state == SyncState::Failed; }));
    const SyncStatus st = dbl.sync->status();
    INFO(st.line());
    CHECK(st.detail.find("too long") != std::string::npos);
    CHECK(st.detail.find("bad range") == std::string::npos);
    CHECK(dbl.engine->alignedLayer() == nullptr);
    // not transient: it stays failed for the same input (a retry would flip the state through Running)
    bool leftFailed = false;
    const auto end = std::chrono::steady_clock::now() + 1500ms;
    while (std::chrono::steady_clock::now() < end)
    {
        lead.pump();
        dbl.pump();
        leftFailed = leftFailed || dbl.sync->status().state != SyncState::Failed;
        std::this_thread::sleep_for(10ms);
    }
    CHECK_FALSE(leftFailed);
}

TEST_CASE("vocal sync: hostile - one instance, unrelated material, a vanishing peer, a corrupt capture", "[vocalsync][hostile][integration]")
{
    TempDir dir;
    const Session s = makeSession(0.3, 1.0);
    {
        Instance solo(dir.path, "Solo");
        solo.play(s.leadTl);
        REQUIRE(solo.engine->waitUntilSettled(kWait));
        REQUIRE(pumpUntil({&solo}, [&] { return solo.sync->status().state == SyncState::NoPeers; }, 30000ms));
        CHECK(solo.engine->alignedLayer() == nullptr);
        CHECK(solo.sync->status().line().find("Waiting for other vocals") == 0);
    }
    // unrelated material: fails with a readable reason, nothing applied
    {
        TempDir d2;
        Instance a(d2.path, "A"), b(d2.path, "B");
        const AudioBuffer other = signals::renderPhrase(signals::leadPhrase(12.0, 1234u), 12.0, kSr, 0.9);
        a.play(s.leadTl);
        b.play(other);
        REQUIRE(a.engine->waitUntilSettled(kWait));
        REQUIRE(b.engine->waitUntilSettled(kWait));
        const bool failedOk = pumpUntil({&a, &b}, [&] { return a.sync->status().state == SyncState::Failed || b.sync->status().state == SyncState::Failed; }, 40000ms);
        INFO("A: " << a.sync->status().line() << " | B: " << b.sync->status().line());
        REQUIRE(failedOk);
        Instance& f = a.sync->status().state == SyncState::Failed ? a : b;
        CHECK_FALSE(f.sync->status().detail.empty());
        CHECK(f.sync->status().line().find("Could not align: ") == 0);
        CHECK(f.engine->alignedLayer() == nullptr);
    }
    // the lead vanishes after the follower aligned: the layer is withdrawn
    {
        TempDir d3;
        auto lead = std::make_unique<Instance>(d3.path, "Lead");
        Instance dbl(d3.path, "Dbl");
        lead->play(s.leadTl);
        dbl.play(s.folTl);
        REQUIRE(lead->engine->waitUntilSettled(kWait));
        REQUIRE(dbl.engine->waitUntilSettled(kWait));
        REQUIRE(pumpUntil({lead.get(), &dbl}, [&] { return dbl.sync->status().state == SyncState::Aligned; }));
        REQUIRE(dbl.engine->alignedLayer() != nullptr);
        lead.reset();
        REQUIRE(pumpUntil({&dbl}, [&] { return dbl.sync->status().state == SyncState::NoPeers; }, 30000ms));
        CHECK(dbl.engine->alignedLayer() == nullptr);
    }
    // the lead's capture file is cut short (half written): readable failure, no crash, nothing applied
    {
        TempDir d4;
        Instance lead(d4.path, "Lead"), dbl(d4.path, "Dbl");
        lead.play(s.leadTl);
        dbl.play(s.folTl);
        REQUIRE(lead.engine->waitUntilSettled(kWait));
        REQUIRE(dbl.engine->waitUntilSettled(kWait));
        lead.pump();
        REQUIRE(::truncate((lead.engine->captureDir() / CaptureStore::kFileName).c_str(), 100) == 0);
        REQUIRE(pumpUntil({&lead, &dbl}, [&] { return dbl.sync->status().state == SyncState::Failed; }, 60000ms));
        CHECK_FALSE(dbl.sync->status().detail.empty());
        CHECK(dbl.engine->alignedLayer() == nullptr);
    }
}

TEST_CASE("vocal sync: equal candidates agree on one lead; Make lead wins and persists", "[vocalsync][integration]")
{
    TempDir dir;
    const Session s = makeSession(0.0, 1.0, 1.0, 0.0);
    Instance a(dir.path, "A"), b(dir.path, "B");
    a.play(s.leadTl);
    b.play(s.leadTl); // identical takes: equal scores
    REQUIRE(a.engine->waitUntilSettled(kWait));
    REQUIRE(b.engine->waitUntilSettled(kWait));
    REQUIRE(pumpUntil({&a, &b}, [&] {
        const auto sa = a.sync->status(), sb = b.sync->status();
        return !sa.leadKey.empty() && sa.leadKey == sb.leadKey;
    }));
    const std::string key0 = a.sync->status().leadKey;
    const bool aIsLead = a.sync->status().state == SyncState::IsLead;
    CHECK(aIsLead != (b.sync->status().state == SyncState::IsLead)); // exactly one lead
    // stable: pumping for a while changes nothing
    for (int i = 0; i < 50; ++i)
    {
        a.pump();
        b.pump();
        REQUIRE(a.sync->status().leadKey == key0);
        REQUIRE(b.sync->status().leadKey == key0);
    }
    // Make lead on the other one: both instances follow, on every instance
    Instance& other = aIsLead ? b : a;
    other.sync->makeLead();
    REQUIRE(pumpUntil({&a, &b}, [&] { return other.sync->status().state == SyncState::IsLead && (aIsLead ? a : b).sync->status().leadKey == other.sync->status().leadKey; }, 30000ms));
    CHECK(other.sync->status().leadIsManual);
    CHECK(other.sync->status().line().find("chosen by you") != std::string::npos);
    // persisted with the state: a new instance restoring the settings keeps the choice
    const auto bytes = other.sync->encodeSettings();
    SyncSettings fresh;
    {
        TempDir d2;
        Instance again(d2.path, "Again");
        REQUIRE(again.sync->restoreSettings(bytes.data(), bytes.size()));
        fresh = again.sync->settings();
        CHECK(fresh.choice.manual);
        CHECK(fresh.choice.key == other.sync->settings().choice.key);
        CHECK(fresh.choice.at == other.sync->settings().choice.at);
        CHECK_FALSE(again.sync->restoreSettings(bytes.data(), 5));
        std::vector<uint8_t> junk(64, 0x41);
        CHECK_FALSE(again.sync->restoreSettings(junk.data(), junk.size()));
    }
    // back to Auto: the newest choice wins on every instance
    other.sync->setAuto();
    REQUIRE(pumpUntil({&a, &b}, [&] { return !a.sync->status().leadIsManual && !b.sync->status().leadIsManual; }, 30000ms));
}

TEST_CASE("plug-in state: wrapper carries engine blob and settings; a legacy blob still loads; garbage never throws",
          "[vocalsync][state]")
{
    const std::vector<uint8_t> engine = {'H', 'V', 'D', 'A', 1, 2, 3, 4, 5};
    const std::vector<uint8_t> sync = {'H', 'V', 'S', 'Y', 1, 9};

    SECTION("round trip")
    {
        const auto w = wrapPluginState(engine, sync);
        const auto u = unwrapPluginState(w.data(), w.size());
        REQUIRE(u.ok);
        CHECK(std::vector<uint8_t>(u.engine, u.engine + u.engineSize) == engine);
        CHECK(std::vector<uint8_t>(u.sync, u.sync + u.syncSize) == sync);
    }
    SECTION("an empty settings block is allowed")
    {
        const auto w = wrapPluginState(engine, {});
        const auto u = unwrapPluginState(w.data(), w.size());
        REQUIRE(u.ok);
        CHECK(u.engineSize == engine.size());
        CHECK(u.syncSize == 0);
    }
    SECTION("a blob saved before this feature is the engine blob, with no settings")
    {
        const auto u = unwrapPluginState(engine.data(), engine.size());
        REQUIRE(u.ok);
        CHECK(u.engine == engine.data());
        CHECK(u.engineSize == engine.size());
        CHECK(u.syncSize == 0);
    }
    SECTION("truncated or lying wrappers are refused")
    {
        const auto w = wrapPluginState(engine, sync);
        for (size_t n = 0; n < w.size(); ++n)
        {
            const auto u = unwrapPluginState(w.data(), n);
            if (n >= 4 && std::memcmp(w.data(), "HVDP", 4) == 0)
                CHECK_FALSE(u.ok);
        }
        auto lie = w;
        lie[5] = 0xff; // engine size far beyond the data
        lie[6] = 0xff;
        lie[7] = 0xff;
        lie[8] = 0x7f;
        CHECK_FALSE(unwrapPluginState(lie.data(), lie.size()).ok);
        CHECK_FALSE(unwrapPluginState(nullptr, 0).ok);
    }
}
