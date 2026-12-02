#include <hvda/persist/SessionMirror.h>
#include <hvda/persist/StateCodec.h>

#include <catch2/catch_test_macros.hpp>

#include <csignal>
#include <cstdlib>
#include <map>
#include <set>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace hvda;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace
{
struct SimulatedCrash : std::runtime_error
{
    SimulatedCrash() : std::runtime_error("simulated crash") {}
};

class FakeClock : public Clock
{
public:
    std::chrono::steady_clock::time_point t{};
    std::chrono::steady_clock::time_point now() const override { return t; }
    void advance(std::chrono::milliseconds d) { t += d; }
};

/// In-memory FileSystem with a call log and a fault seam: crashBefore("rename") throws before that call
/// takes effect; tornWrite leaves half the bytes behind in the file when crashing in writeFile.
class FaultFs : public FileSystem
{
public:
    std::map<fs::path, std::vector<uint8_t>> files;
    std::vector<std::string> log;
    std::string crashOp;
    bool tornWrite = false;

    void writeFile(const fs::path& p, const std::vector<uint8_t>& b) override
    {
        log.push_back("write:" + p.filename().string());
        if (crashOp == "write")
        {
            if (tornWrite)
                files[p].assign(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(b.size() / 2));
            throw SimulatedCrash{};
        }
        files[p] = b;
    }
    void fsyncFile(const fs::path& p) override
    {
        log.push_back("fsyncFile:" + p.filename().string());
        if (crashOp == "fsyncFile") throw SimulatedCrash{};
    }
    void rename(const fs::path& a, const fs::path& b) override
    {
        log.push_back("rename:" + a.filename().string() + "->" + b.filename().string());
        if (crashOp == "rename") throw SimulatedCrash{};
        files[b] = std::move(files.at(a));
        files.erase(a);
    }
    void fsyncDir(const fs::path&) override
    {
        log.push_back("fsyncDir");
        if (crashOp == "fsyncDir") throw SimulatedCrash{};
    }
    std::optional<std::vector<uint8_t>> read(const fs::path& p) override
    {
        auto it = files.find(p);
        if (it == files.end()) return std::nullopt;
        return it->second;
    }
};

std::array<uint8_t, 16> keyOf(uint8_t b)
{
    std::array<uint8_t, 16> k{};
    k.fill(b);
    return k;
}

/// A state whose revision r carries r ops, so recovered content can be checked against the revision.
SessionState stateAt(uint64_t rev, uint8_t keyByte = 1)
{
    SessionState s;
    s.schemaVersion = kSchemaVersion;
    s.revision = rev;
    s.sessionKey = keyOf(keyByte);
    ModificationState m;
    m.modPersistentId = "mod";
    m.sourcePersistentId = "src";
    m.sharedGroupId = "grp";
    for (uint64_t i = 0; i < rev; ++i)
        m.edits.append({0, OpType::SetTransition, {static_cast<int64_t>(i), static_cast<int64_t>(i) + 1}, {}});
    s.modifications.push_back(m);
    return s;
}

size_t opCount(const SessionState& s) { return s.modifications.at(0).edits.ops().size(); }

fs::path makeTempDir(const char* tag)
{
    auto d = fs::temp_directory_path() / (std::string("hvda_mirror_") + tag + "_" + std::to_string(::getpid()));
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

const fs::path kRoot = "/mem/Sessions";
} // namespace

TEST_CASE("mirror_debounces_writes")
{
    FaultFs f;
    FakeClock c;
    SessionMirror m(kRoot, f, c, 250ms);
    m.noteChanged(stateAt(1));
    m.tick();
    CHECK(f.log.empty());
    c.advance(200ms);
    m.noteChanged(stateAt(2)); // restarts the window
    c.advance(200ms);
    m.tick();
    CHECK(f.log.empty());
    CHECK(m.hasPending());
    c.advance(50ms);
    m.tick();
    CHECK_FALSE(m.hasPending());
    CHECK(m.latestRevision(keyOf(1)) == 2u); // coalesced into one write of the latest state
    CHECK(f.log.size() == 4);
    m.tick(); // nothing pending: no further write
    CHECK(f.log.size() == 4);
}

TEST_CASE("mirror_starvation_cap")
{
    FaultFs f;
    FakeClock c;
    SessionMirror m(kRoot, f, c, 100ms);
    for (int i = 1; i <= 30; ++i)
    {
        m.noteChanged(stateAt(static_cast<uint64_t>(i)));
        c.advance(50ms); // never idle for the full debounce
        m.tick();
    }
    CHECK(m.latestRevision(keyOf(1)).has_value());
}

TEST_CASE("mirror_flush_now")
{
    FaultFs f;
    FakeClock c;
    SessionMirror m(kRoot, f, c, 250ms);
    m.flushNow(); // nothing pending
    CHECK(f.log.empty());
    m.noteChanged(stateAt(5));
    m.flushNow();
    CHECK(m.latestRevision(keyOf(1)) == 5u);
    CHECK_FALSE(m.hasPending());
}

TEST_CASE("mirror_fsync_before_rename")
{
    FaultFs f;
    FakeClock c;
    SessionMirror m(kRoot, f, c);
    m.noteChanged(stateAt(1));
    m.flushNow();
    REQUIRE(f.log.size() == 4);
    CHECK(f.log[0] == "write:gen0.hvda.tmp");
    CHECK(f.log[1] == "fsyncFile:gen0.hvda.tmp");
    CHECK(f.log[2] == "rename:gen0.hvda.tmp->gen0.hvda");
    CHECK(f.log[3] == "fsyncDir");
}

TEST_CASE("mirror_crash_between_write_and_rename")
{
    for (const char* op : {"write", "fsyncFile", "rename"})
    {
        for (bool torn : {false, true})
        {
            FaultFs f;
            FakeClock c;
            SessionMirror m(kRoot, f, c);
            m.noteChanged(stateAt(1));
            m.flushNow();
            m.noteChanged(stateAt(2));
            m.flushNow();
            f.crashOp = op;
            f.tornWrite = torn;
            m.noteChanged(stateAt(3));
            m.flushNow(); // "crashes": failure is contained, change stays pending
            CHECK(m.failureCount() == 1);
            CHECK(m.hasPending());
            // A fresh mirror (the restarted process) sees only what is durable.
            FakeClock c2;
            SessionMirror after(kRoot, f, c2);
            auto r = after.recover(keyOf(1));
            REQUIRE(r.has_value());
            CHECK(r->revision == 2u);
            CHECK(opCount(*r) == 2);
        }
    }
}

TEST_CASE("mirror_retries_after_failure")
{
    FaultFs f;
    FakeClock c;
    SessionMirror m(kRoot, f, c);
    f.crashOp = "rename";
    m.noteChanged(stateAt(1));
    m.flushNow();
    REQUIRE(m.hasPending());
    f.crashOp.clear();
    m.flushNow();
    CHECK_FALSE(m.hasPending());
    CHECK(m.latestRevision(keyOf(1)) == 1u);
}

TEST_CASE("mirror_recover_latest_valid")
{
    FaultFs f;
    FakeClock c;
    SessionMirror m(kRoot, f, c);
    CHECK_FALSE(m.recover(keyOf(1)).has_value());
    CHECK_FALSE(m.latestRevision(keyOf(1)).has_value());
    for (uint64_t r = 1; r <= 5; ++r) // five writes, three generations kept
    {
        m.noteChanged(stateAt(r));
        m.flushNow();
    }
    CHECK(m.latestRevision(keyOf(1)) == 5u);
    int gens = 0;
    for (auto& kv : f.files)
        if (kv.first.extension() == ".hvda") ++gens;
    CHECK(gens == 3);

    // Corrupt the newest generation: recovery falls back to the next newest.
    for (auto& kv : f.files)
    {
        auto r = decode(kv.second);
        if (r.state && r.state->revision == 5)
            kv.second[kv.second.size() / 2] ^= 0xFF;
    }
    auto r = m.recover(keyOf(1));
    REQUIRE(r.has_value());
    CHECK(r->revision == 4u);
    CHECK(opCount(*r) == 4);
    // Truncate that one too.
    for (auto& kv : f.files)
    {
        auto d = decode(kv.second);
        if (d.state && d.state->revision == 4)
            kv.second.resize(10);
    }
    CHECK(m.latestRevision(keyOf(1)) == 3u);
    // All corrupt: nothing to recover.
    for (auto& kv : f.files)
        kv.second.assign(3, 0);
    CHECK_FALSE(m.recover(keyOf(1)).has_value());

    // A restarted mirror keeps writing without clobbering the newest valid generation.
    FaultFs f2;
    FakeClock c2;
    {
        SessionMirror a(kRoot, f2, c2);
        for (uint64_t r2 = 1; r2 <= 3; ++r2) { a.noteChanged(stateAt(r2)); a.flushNow(); }
    }
    SessionMirror b(kRoot, f2, c2);
    b.noteChanged(stateAt(4));
    b.flushNow();
    CHECK(b.latestRevision(keyOf(1)) == 4u);
    CHECK(b.recover(keyOf(1))->revision == 4u);
}

TEST_CASE("mirror_saveas_sessions_isolated")
{
    FaultFs f;
    FakeClock c;
    SessionMirror m(kRoot, f, c);
    m.noteChanged(stateAt(3, 1));
    m.flushNow();
    m.noteChanged(stateAt(7, 2));
    m.flushNow();
    CHECK(m.latestRevision(keyOf(1)) == 3u);
    CHECK(m.latestRevision(keyOf(2)) == 7u);
    CHECK_FALSE(m.recover(keyOf(3)).has_value());
    CHECK(m.recover(keyOf(2))->sessionKey == keyOf(2));

    // Keys derive from sorted source ids + hashes: order-independent, content-sensitive.
    std::array<uint8_t, 32> h1{}, h2{};
    h1.fill(1);
    h2.fill(2);
    auto k1 = sessionKeyFor({{"a", h1}, {"b", h2}});
    CHECK(k1 == sessionKeyFor({{"b", h2}, {"a", h1}}));
    CHECK(k1 != sessionKeyFor({{"a", h2}, {"b", h2}}));
    CHECK(k1 != sessionKeyFor({{"a", h1}}));
    CHECK(sessionKeyFor({}) != std::array<uint8_t, 16>{});
    CHECK(sessionKeyHex(k1).size() == 32);
}

TEST_CASE("mirror_tests_use_tempdir")
{
    const fs::path def = defaultSessionsRoot();
    CHECK(def.string().find("Library/Application Support/HVDA/Sessions") != std::string::npos);
    auto snapshot = [&]() {
        struct Snap { bool exists; std::set<std::string> names; fs::file_time_type mtime; };
        Snap s{fs::exists(def), {}, {}};
        std::error_code ec;
        if (s.exists)
        {
            s.mtime = fs::last_write_time(def, ec);
            for (auto& e : fs::recursive_directory_iterator(def, ec))
                s.names.insert(e.path().string());
        }
        return s;
    };
    const auto before = snapshot();

    const fs::path tmp = makeTempDir("tempdir");
    REQUIRE(tmp.string().rfind(fs::temp_directory_path().string(), 0) == 0);
    PosixFileSystem pfs;
    SteadyClock clock;
    {
        SessionMirror m(tmp, pfs, clock, 1ms);
        m.noteChanged(stateAt(2));
        m.flushNow();
        CHECK(m.latestRevision(keyOf(1)) == 2u);
        CHECK(fs::exists(tmp / sessionKeyHex(keyOf(1)) / "gen0.hvda"));
    }
    const auto after = snapshot();
    CHECK(after.exists == before.exists);
    CHECK(after.names == before.names);
    if (before.exists)
        CHECK((after.mtime == before.mtime));
    fs::remove_all(tmp);
}

// Real process, real filesystem, real clock, SIGKILL. Uses fork(): the child never starts threads and
// leaves via _exit, so it is safe under ASan/TSan as long as the parent test binary is single-threaded
// at the fork point (Catch2 runs tests on the main thread).
TEST_CASE("mirror_sigkill_window")
{
    constexpr uint64_t kEdits = 40;
    // mode 0: kill mid-stream after the child reports a durable revision >= 10.
    // mode 1: kill after the child reports every edit durable.
    for (int mode = 0; mode < 2; ++mode)
    {
        const fs::path dir = makeTempDir(mode == 0 ? "kill0" : "kill1");
        int pfd[2];
        REQUIRE(::pipe(pfd) == 0);
        const pid_t pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0)
        {
            ::close(pfd[0]);
            PosixFileSystem pfs;
            SteadyClock clock;
            SessionMirror m(dir, pfs, clock, 20ms);
            uint64_t reported = 0;
            for (uint64_t r = 1;; )
            {
                if (r <= kEdits)
                {
                    m.noteChanged(stateAt(r));
                    ++r;
                    if ((r - 1) % 5 == 0)
                        std::this_thread::sleep_for(45ms); // idle longer than the debounce
                    else
                        std::this_thread::sleep_for(3ms);
                }
                m.tick();
                if (auto d = m.latestRevision(keyOf(1)); d && *d > reported)
                {
                    reported = *d;
                    if (::write(pfd[1], &reported, sizeof reported) != static_cast<ssize_t>(sizeof reported))
                        ::_exit(2);
                }
                if (r > kEdits)
                    std::this_thread::sleep_for(2ms);
            }
        }
        ::close(pfd[1]);
        uint64_t durable = 0, v = 0;
        const uint64_t goal = mode == 0 ? 10 : kEdits;
        while (durable < goal)
        {
            const ssize_t n = ::read(pfd[0], &v, sizeof v);
            REQUIRE(n == static_cast<ssize_t>(sizeof v));
            durable = v;
        }
        ::kill(pid, SIGKILL);
        int status = 0;
        REQUIRE(::waitpid(pid, &status, 0) == pid);
        CHECK(WIFSIGNALED(status));
        ::close(pfd[0]);

        PosixFileSystem pfs;
        SteadyClock clock;
        SessionMirror m(dir, pfs, clock, 20ms);
        auto r = m.recover(keyOf(1));
        REQUIRE(r.has_value());
        CHECK(r->revision >= durable); // every edit the child saw durable survives the kill
        CHECK(r->revision <= kEdits);
        CHECK(opCount(*r) == r->revision); // content matches revision: no torn state
        if (mode == 1)
            CHECK(r->revision == kEdits);
        fs::remove_all(dir);
    }
}
