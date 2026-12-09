#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

#include <hvda/plugin/CaptureStore.h>
#include <hvda/plugin/PeerRegistry.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <sstream>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <ctime>

// HVDA Editor for Logic, peer discovery probe (PeerRegistry): in-process list, heartbeat files, stale /
// malformed handling, atomic writes and the cross-instance capture read.

using namespace hvda::plugin;
using hvda::test::TempDir;

namespace
{
double wallNow()
{
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

PeerRegistry::Config cfgFor(const std::filesystem::path& root, bool log = false)
{
    PeerRegistry::Config c;
    c.peersDir = root / "Peers";
    if (log)
        c.logFile = root / "Logs" / "peers.log";
    return c;
}

void writeText(const std::filesystem::path& p, const std::string& s)
{
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

PeerRecord fakeRemote(const std::string& id, double heartbeat, int64_t pid = 1)
{
    PeerRecord r;
    r.instanceId = id;
    r.pid = pid;
    r.trackName = "Remote";
    r.heartbeat = heartbeat;
    return r;
}

std::string slurp(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
} // namespace

TEST_CASE("peer_inprocess: two registries see each other and destroying one removes it", "[peers]")
{
    TempDir dir;
    auto a = std::make_unique<PeerRegistry>(cfgFor(dir.path));
    auto b = std::make_unique<PeerRegistry>(cfgFor(dir.path));
    a->setIdentity("Lead Vox", 0xff112233u);
    b->setIdentity("Dbl L", 0);
    a->refresh();
    b->refresh();
    for (auto* r : {a.get(), b.get()})
    {
        const auto s = r->snapshot();
        CHECK(s.total() == 2);
        CHECK(s.sameProcess() == 2);
        CHECK(s.otherProcess() == 0);
        CHECK(s.entries.front().isSelf);
    }
    CHECK(a->snapshot().entries[1].rec.trackName == "Dbl L");
    CHECK(a->summary().find("Peers: 2 (same process 2, other process 0)") == 0);

    const auto bFile = dir.path / "Peers" / (b->instanceId() + ".json");
    REQUIRE(b->writeHeartbeat());
    CHECK(std::filesystem::exists(bFile));
    b.reset();
    CHECK_FALSE(std::filesystem::exists(bFile)); // deleted on destruction
    a->refresh();
    CHECK(a->snapshot().total() == 1);
}

TEST_CASE("peer_inprocess: registries of different peer directories are separate worlds", "[peers]")
{
    TempDir d1, d2;
    PeerRegistry a(cfgFor(d1.path)), b(cfgFor(d2.path));
    a.refresh();
    CHECK(a.snapshot().total() == 1);
}

TEST_CASE("peer_files: another process is found through its heartbeat file; stale and malformed files are ignored", "[peers]")
{
    TempDir dir;
    const auto peers = dir.path / "Peers";
    PeerRegistry me(cfgFor(dir.path));
    me.setIdentity("Me", 0);

    PeerRecord fresh = fakeRemote("remote-fresh", wallNow(), ::getpid() + 1);
    fresh.trackName = "Other Proc";
    writeText(peers / "remote-fresh.json", PeerRegistry::encode(fresh));
    writeText(peers / "remote-stale.json", PeerRegistry::encode(fakeRemote("remote-stale", wallNow() - 5.0)));      // > 3 s old
    writeText(peers / "remote-future.json", PeerRegistry::encode(fakeRemote("remote-future", wallNow() + 60.0)));    // bogus clock
    writeText(peers / "bad-empty.json", "");
    writeText(peers / "bad-garbage.json", "{not json at all");
    writeText(peers / "bad-truncated.json", PeerRegistry::encode(fakeRemote("bad-truncated", wallNow())).substr(0, 40));
    writeText(peers / "bad-binary.json", std::string("\x00\xff\x01{[", 5));
    writeText(peers / "bad-types.json", R"({"instanceId":7,"pid":"x","heartbeat":[]})");
    writeText(peers / "bad-id.json", R"({"instanceId":"../../etc/x","pid":1,"heartbeat":)" + std::to_string(wallNow()) + "}");
    writeText(peers / "bad-range.json", R"({"instanceId":"r1","pid":1,"heartbeat":)" + std::to_string(wallNow()) + R"(,"ranges":[[5,1]]})");
    writeText(peers / "bad-deep.json", std::string(5000, '[') + std::string(5000, ']'));
    writeText(peers / "notes.txt", "ignored");

    me.refresh();
    const auto s = me.snapshot();
    REQUIRE(s.total() == 2);
    CHECK(s.entries[1].rec.instanceId == "remote-fresh");
    CHECK(s.entries[1].viaFile);
    CHECK_FALSE(s.entries[1].sameProcess);
    CHECK(s.otherProcess() == 1);
    CHECK(s.summary().find("other process 1") != std::string::npos);
    CHECK(std::filesystem::exists(peers / "remote-stale.json")); // ignored, not deleted (not old enough for cleanup)
}

TEST_CASE("peer_files: very old heartbeat files of dead instances are cleaned up", "[peers]")
{
    TempDir dir;
    PeerRegistry me(cfgFor(dir.path));
    const auto old = dir.path / "Peers" / "dead.json";
    writeText(old, PeerRegistry::encode(fakeRemote("dead", wallNow() - 3600.0)));
    me.refresh();
    CHECK_FALSE(std::filesystem::exists(old));
}

TEST_CASE("peer_files: an instance in this process that is not in the registry list is same-process via its file", "[peers]")
{
    TempDir dir;
    PeerRegistry me(cfgFor(dir.path));
    writeText(dir.path / "Peers" / "sibling.json", PeerRegistry::encode(fakeRemote("sibling", wallNow(), ::getpid())));
    me.refresh();
    REQUIRE(me.snapshot().total() == 2);
    CHECK(me.snapshot().sameProcess() == 2);
    CHECK(me.snapshot().entries[1].viaFile);
}

TEST_CASE("peer_codec: a record round-trips, including escapes, colour and ranges", "[peers]")
{
    PeerRecord r;
    r.instanceId = "abc-123_X";
    r.pid = 4242;
    r.trackName = "Lead \"Vox\" \\ \n\t \xc3\xa9 \x01";
    r.trackColour = 0xff8040c0u;
    r.sampleRate = 44100.0;
    r.ranges = {{0, 48000}, {96000, 192000}};
    r.capturePath = "/Users/x/Music/HVDA/Captures/ab/capture.wav";
    r.heartbeat = 1234567890.125;
    PeerRecord back;
    REQUIRE(PeerRegistry::decode(PeerRegistry::encode(r), back));
    CHECK(back.instanceId == r.instanceId);
    CHECK(back.pid == r.pid);
    CHECK(back.trackName == r.trackName);
    CHECK(back.trackColour == r.trackColour);
    CHECK(back.sampleRate == r.sampleRate);
    CHECK(back.ranges == r.ranges);
    CHECK(back.capturePath == r.capturePath);
    CHECK(back.heartbeat == r.heartbeat);
}

TEST_CASE("peer_atomic_write: a reader never sees a partial heartbeat file", "[peers]")
{
    TempDir dir;
    PeerRegistry w(cfgFor(dir.path));
    const auto file = dir.path / "Peers" / (w.instanceId() + ".json");
    w.setIdentity("x", 0);
    REQUIRE(w.writeHeartbeat());

    std::atomic<bool> stop{false};
    std::atomic<long> reads{0}, partial{0};
    std::thread reader([&] {
        while (!stop.load())
        {
            std::ifstream f(file, std::ios::binary);
            if (!f)
                continue; // never absent either, but a miss is not a partial read
            std::stringstream ss;
            ss << f.rdbuf();
            PeerRecord r;
            if (!PeerRegistry::decode(ss.str(), r))
                partial.fetch_add(1);
            reads.fetch_add(1);
        }
    });
    for (int i = 0; i < 600; ++i)
    {
        std::vector<std::pair<int64_t, int64_t>> ranges;
        const int n = (i % 2 == 0) ? 3000 : 1; // big then tiny: a torn write would leave a tail or a short file
        for (int k = 0; k < n; ++k)
            ranges.emplace_back(k * 100, k * 100 + 50);
        w.setIdentity(std::string(static_cast<size_t>(1 + (i % 7) * 40), 'n'), 0);
        w.setCapture(48000.0, std::move(ranges), "/tmp/capture.wav");
        REQUIRE(w.writeHeartbeat());
    }
    stop = true;
    reader.join();
    CHECK(reads.load() > 0);
    CHECK(partial.load() == 0);
}

TEST_CASE("peer_capture_read: a peer's capture.wav is opened read-only and its length read (writer still holds the lock)", "[peers]")
{
    TempDir dir;
    CaptureStore store;
    const auto capDir = dir.path / "Captures" / "k1";
    REQUIRE(store.create(capDir, 48000.0, 2) == CaptureStore::OpenResult::Ok);
    std::vector<float> l(48000, 0.1f), r(48000, 0.2f);
    const float* in[2] = {l.data(), r.data()};
    REQUIRE(store.write(0, in, 2, 48000));
    REQUIRE(store.write(48000, in, 2, 24000)); // 1.5 s

    const auto len = PeerRegistry::readCaptureLength(capDir / "capture.wav");
    REQUIRE(len.ok);
    CHECK(len.frames == 72000);
    CHECK(len.channels == 2);
    CHECK(len.seconds() == 1.5);

    // through the registry: another "process" publishes that capture
    PeerRegistry me(cfgFor(dir.path, true));
    me.setIdentity("Me", 0);
    PeerRecord rem = fakeRemote("remote-cap", wallNow(), ::getpid() + 1);
    rem.sampleRate = 48000.0;
    rem.ranges = {{0, 72000}};
    rem.capturePath = (capDir / "capture.wav").string();
    writeText(dir.path / "Peers" / "remote-cap.json", PeerRegistry::encode(rem));
    me.refresh();
    const auto s = me.snapshot();
    REQUIRE(s.total() == 2);
    CHECK(s.entries[1].hasCapture);
    CHECK(s.entries[1].length.ok);
    CHECK(s.summary().find("Remote [1.5 s]") != std::string::npos);
    CHECK(s.summary().find("Me (this) [no capture]") != std::string::npos);

    // the log names the peer, its pid, the process type and the length
    const std::string log = slurp(dir.path / "Logs" / "peers.log");
    CHECK(log.find("peers=2") != std::string::npos);
    CHECK(log.find("inst=remote-cap pid=" + std::to_string(::getpid() + 1) + " other-process via-file capture-length=1.5s") != std::string::npos);
}

TEST_CASE("peer_capture_read: unreadable or foreign capture paths report an error instead of failing", "[peers]")
{
    TempDir dir;
    CHECK_FALSE(PeerRegistry::readCaptureLength(dir.path / "nope" / "capture.wav").ok);
    CHECK_FALSE(PeerRegistry::readCaptureLength(dir.path / "nope" / "capture.wav").error.empty());
    CHECK_FALSE(PeerRegistry::readCaptureLength("/etc/hosts").ok);        // not named capture.wav
    CHECK_FALSE(PeerRegistry::readCaptureLength("relative/capture.wav").ok);
    writeText(dir.path / "junk" / "capture.wav", "this is not a wav file, just text of some length");
    CHECK(PeerRegistry::readCaptureLength(dir.path / "junk" / "capture.wav").error == "not a WAV file");

    PeerRegistry me(cfgFor(dir.path, true));
    PeerRecord rem = fakeRemote("remote-bad", wallNow(), ::getpid() + 1);
    rem.capturePath = (dir.path / "nope" / "capture.wav").string();
    writeText(dir.path / "Peers" / "remote-bad.json", PeerRegistry::encode(rem));
    me.refresh();
    REQUIRE(me.snapshot().total() == 2);
    CHECK(me.summary().find("[read failed: open: ") != std::string::npos);
    CHECK(slurp(dir.path / "Logs" / "peers.log").find("capture-read-error=\"open: ") != std::string::npos);
}

TEST_CASE("peer_log: one line per change, none while nothing changes", "[peers]")
{
    TempDir dir;
    auto a = std::make_unique<PeerRegistry>(cfgFor(dir.path, true));
    a->setIdentity("A", 0);
    a->refresh();
    a->refresh();
    const auto lines = [&] {
        std::istringstream in(slurp(dir.path / "Logs" / "peers.log"));
        int n = 0;
        for (std::string l; std::getline(in, l);)
            ++n;
        return n;
    };
    CHECK(lines() == 1);
    PeerRegistry b(cfgFor(dir.path));
    b.setIdentity("B", 0);
    a->refresh();
    CHECK(lines() == 2);
    a->refresh();
    CHECK(lines() == 2);
}

// ---------------------------------------------------------------- fix round 1: failures leave a trace

TEST_CASE("peer_errors: a heartbeat write denial is recorded, shown in the summary and logged", "[peers]")
{
    if (::geteuid() == 0)
        SKIP("root ignores directory permissions");
    TempDir dir;
    PeerRegistry me(cfgFor(dir.path, true));
    const auto peers = dir.path / "Peers";
    ::chmod(peers.c_str(), 0555); // a sandbox write denial
    CHECK_FALSE(me.writeHeartbeat());
    me.refresh();
    ::chmod(peers.c_str(), 0755);
    const auto s = me.snapshot();
    CHECK(s.heartbeatError.find("open: ") == 0);
    CHECK(s.summary().find("heartbeat-write-error=\"open: ") != std::string::npos);
    CHECK(slurp(dir.path / "Logs" / "peers.log").find("heartbeat-write-error=\"open: ") != std::string::npos);
    CHECK(me.writeHeartbeat()); // recovers and the error clears
    me.refresh();
    CHECK(me.snapshot().heartbeatError.empty());
    CHECK(me.summary().find("heartbeat-write-error") == std::string::npos);
}

TEST_CASE("peer_errors: an unwritable log is recorded and shown (stderr fallback), never fatal", "[peers]")
{
    TempDir dir;
    writeText(dir.path / "blocker", "a regular file where the Logs directory should be");
    auto c = cfgFor(dir.path);
    c.logFile = dir.path / "blocker" / "Logs" / "peers.log";
    PeerRegistry me(c);
    me.refresh();
    const auto s = me.snapshot();
    CHECK_FALSE(s.logError.empty());
    CHECK(s.summary().find("log-error=\"") != std::string::npos);
}

TEST_CASE("peer_skipped: stale, bad and future-dated files are counted and logged", "[peers]")
{
    TempDir dir;
    const auto peers = dir.path / "Peers";
    PeerRegistry me(cfgFor(dir.path, true));
    writeText(peers / "s1.json", PeerRegistry::encode(fakeRemote("s1", wallNow() - 4.2)));
    writeText(peers / "s2.json", PeerRegistry::encode(fakeRemote("s2", wallNow() - 3.5)));
    writeText(peers / "f1.json", PeerRegistry::encode(fakeRemote("f1", wallNow() + 60.0)));
    writeText(peers / "b1.json", "{nope");
    writeText(peers / "b2.json", "");
    me.refresh();
    const auto s = me.snapshot();
    CHECK(s.skippedStale == 2);
    CHECK(s.skippedFuture == 1);
    CHECK(s.skippedBad == 2);
    CHECK(s.oldestStaleSeconds > 4.0);
    CHECK(s.oldestStaleSeconds < 6.0);
    CHECK(s.summary().find("skipped-stale=2(4.") != std::string::npos);
    const std::string log = slurp(dir.path / "Logs" / "peers.log");
    CHECK(log.find("skipped-stale=2(4.") != std::string::npos);
    CHECK(log.find("skipped-bad=2") != std::string::npos);
    CHECK(log.find("skipped-future=1") != std::string::npos);
}

TEST_CASE("peer_cleanup: old .tmp heartbeat leftovers are deleted, fresh ones stay", "[peers]")
{
    TempDir dir;
    const auto peers = dir.path / "Peers";
    PeerRegistry me(cfgFor(dir.path));
    writeText(peers / ".dead.json.tmp", "{");
    writeText(peers / ".fresh.json.tmp", "{");
    struct timeval tv[2];
    tv[0].tv_sec = tv[1].tv_sec = ::time(nullptr) - 7200;
    tv[0].tv_usec = tv[1].tv_usec = 0;
    REQUIRE(::utimes((peers / ".dead.json.tmp").c_str(), tv) == 0);
    me.refresh();
    CHECK_FALSE(std::filesystem::exists(peers / ".dead.json.tmp"));
    CHECK(std::filesystem::exists(peers / ".fresh.json.tmp"));
}

TEST_CASE("peer_capture_read: a FIFO or directory named capture.wav is refused without blocking", "[peers]")
{
    TempDir dir;
    std::filesystem::create_directories(dir.path / "fifo");
    REQUIRE(::mkfifo((dir.path / "fifo" / "capture.wav").c_str(), 0600) == 0);
    const auto r = PeerRegistry::readCaptureLength(dir.path / "fifo" / "capture.wav");
    CHECK_FALSE(r.ok);
    CHECK(r.error == "not a regular file");
    std::filesystem::create_directories(dir.path / "d" / "capture.wav");
    CHECK_FALSE(PeerRegistry::readCaptureLength(dir.path / "d" / "capture.wav").ok);
}

TEST_CASE("peer_codec: a fragmented capture is capped at 8192 ranges so the heartbeat stays decodable", "[peers]")
{
    PeerRecord r = fakeRemote("frag", wallNow());
    for (int64_t k = 0; k < 20000; ++k)
        r.ranges.emplace_back(k * 100, k * 100 + 50 + (k % 7)); // gaps of 43..49 frames
    PeerRecord back;
    REQUIRE(PeerRegistry::decode(PeerRegistry::encode(r), back));
    CHECK(back.ranges.size() <= 8192);
    CHECK(back.ranges.size() > 4000);
    CHECK(back.ranges.front().first == r.ranges.front().first);
    CHECK(back.ranges.back().second == r.ranges.back().second);
    PeerRecord small = fakeRemote("small", wallNow()); // a normal capture is untouched
    small.ranges = {{0, 10}, {20, 30}};
    REQUIRE(PeerRegistry::decode(PeerRegistry::encode(small), back));
    CHECK(back.ranges == small.ranges);
}
