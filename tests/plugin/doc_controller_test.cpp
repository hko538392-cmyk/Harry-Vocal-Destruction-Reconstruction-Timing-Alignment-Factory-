#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

#include <hvda/persist/SessionMirror.h>
#include <hvda/persist/StateCodec.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

using namespace hvda;
using namespace hvda::plugin;
using namespace hvda::test;
using namespace std::chrono_literals;

namespace
{
constexpr auto kWait = 120000ms;

size_t opsOf(const SessionState& st, const std::string& modId)
{
    for (const auto& m : st.modifications)
        if (m.modPersistentId == modId)
            return m.edits.ops().size();
    return SIZE_MAX;
}

bool hasMod(const SessionState& st, const std::string& modId)
{
    return std::any_of(st.modifications.begin(), st.modifications.end(),
                       [&](const ModificationState& m) { return m.modPersistentId == modId; });
}

/// Loads (enables access to) a source and waits until it is analysed.
std::shared_ptr<FakeReader> load(ControllerCore& core, const std::string& id, std::shared_ptr<const AudioBuffer> audio)
{
    auto reader = std::make_shared<FakeReader>(audio);
    core.sampleAccessChanged(id, true, reader);
    REQUIRE(core.waitForAnalysisIdle(kWait));
    return reader;
}
} // namespace

TEST_CASE("doc_controller_store_without_editor: store/restore work with no editor, honour filters and remap archive IDs",
          "[plugin]")
{
    auto audio = phrase(48000.0);
    std::vector<uint8_t> blob, partial;
    {
        ControllerCore core({});
        core.sourceCreated(descFor("src-A", *audio));
        core.modificationCreated("mod-1", "src-A", std::nullopt);
        core.modificationCreated("mod-2", "src-A", std::nullopt);
        core.modificationCreated("mod-1-clone", "src-A", std::string("mod-1")); // take edits: shared group
        REQUIRE(core.isPreservingSourceSignal("mod-1"));
        core.applyEdit("mod-1", setNote({1000, 9000}, 150.0f));
        core.applyEdit("mod-1", setNote({12000, 20000}, -80.0f));
        core.applyEdit("mod-2", setNote({4000, 8000}, 300.0f));
        CHECK_FALSE(core.isPreservingSourceSignal("mod-1"));
        CHECK_FALSE(core.isPreservingSourceSignal("mod-1-clone")); // shares mod-1's edits

        // No editor exists anywhere in this test: store is a pure controller operation.
        blob = core.store();
        partial = core.store([](const std::string& id) { return id == "mod-2"; });
    }
    {
        const DecodeResult all = decode(blob);
        REQUIRE(all.status == DecodeStatus::Ok);
        CHECK(opsOf(*all.state, "mod-1") == 2);
        CHECK(opsOf(*all.state, "mod-1-clone") == 2);
        CHECK(opsOf(*all.state, "mod-2") == 1);
        const DecodeResult part = decode(partial);
        REQUIRE(part.status == DecodeStatus::Ok);
        CHECK(part.state->modifications.size() == 1);
        CHECK(hasMod(*part.state, "mod-2"));
    }

    // Restore into a new document whose live persistent IDs differ from the archived ones; the filter
    // restores mod-1 (+ its clone) but not mod-2, whose live edits must survive untouched.
    ControllerCore core({});
    core.sourceCreated(descFor("live-src", *audio));
    core.modificationCreated("live-1", "live-src", std::nullopt);
    core.modificationCreated("live-1c", "live-src", std::nullopt);
    core.modificationCreated("live-2", "live-src", std::nullopt);
    core.applyEdit("live-2", setNote({100, 200}, 50.0f));
    RestoreMapping map;
    map.modification = [](const std::string& id) -> std::optional<std::string> {
        if (id == "mod-1")
            return std::string("live-1");
        if (id == "mod-1-clone")
            return std::string("live-1c");
        return std::nullopt; // mod-2 filtered out
    };
    map.source = [](const std::string& id) -> std::optional<std::string> {
        return id == "src-A" ? std::optional<std::string>("live-src") : std::nullopt;
    };
    const RestoreReport rep = core.restore(blob.data(), blob.size(), map);
    REQUIRE(rep.status == DecodeStatus::Ok);
    CHECK(rep.applied);
    CHECK(rep.modificationsRestored == 2);
    CHECK_FALSE(rep.recoveryAvailable);
    const auto st = core.snapshot();
    REQUIRE(st);
    CHECK(opsOf(*st, "live-1") == 2);
    CHECK(opsOf(*st, "live-1c") == 2);
    CHECK(opsOf(*st, "live-2") == 1); // its own live edit, not the archived mod-2's
    CHECK_FALSE(hasMod(*st, "mod-1"));
    CHECK_FALSE(hasMod(*st, "mod-2"));
    // The take-edit group survived the round trip: an edit on one is seen by the other.
    core.applyEdit("live-1", setNote({30000, 31000}, 10.0f));
    CHECK(opsOf(*core.snapshot(), "live-1c") == 3);
    // Restored mod with edits is not signal-preserving; an untouched one is.
    core.modificationCreated("live-3", "live-src", std::nullopt);
    CHECK(core.isPreservingSourceSignal("live-3"));
}

TEST_CASE("doc_controller_older_blob_offers_mirror: blob rev 5, mirror rev 9 -> recoveryAvailable, nothing dropped",
          "[plugin]")
{
    TempDir dir;
    const std::array<uint8_t, 16> key{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

    SessionState blobState;
    blobState.schemaVersion = kSchemaVersion;
    blobState.revision = 5;
    blobState.sessionKey = key;
    {
        EditList l;
        l.append(setNote({100, 900}, 120.0f));
        blobState.modifications.push_back({"mod-1", "src-A", "g1", l});
    }
    SessionState mirrorState = blobState;
    mirrorState.revision = 9;
    {
        EditList l;
        for (int i = 0; i < 4; ++i)
            l.append(setNote({100 + 1000 * i, 900 + 1000 * i}, 50.0f * static_cast<float>(i + 1)));
        mirrorState.modifications[0].edits = l;
    }
    {
        PosixFileSystem fs;
        SteadyClock clock;
        SessionMirror mirror(dir.path, fs, clock);
        mirror.noteChanged(mirrorState);
        mirror.flushNow();
        REQUIRE(mirror.latestRevision(key) == std::optional<uint64_t>(9));
    }

    ControllerCore::Config cfg;
    cfg.mirrorRoot = dir.path;
    ControllerCore core(cfg);
    auto audio = phrase(48000.0);
    core.sourceCreated(descFor("src-A", *audio));
    core.modificationCreated("mod-1", "src-A", std::nullopt);
    const auto blob = encode(blobState);
    const RestoreReport rep = core.restore(blob.data(), blob.size(), {});
    CHECK(rep.status == DecodeStatus::Ok);
    CHECK(rep.applied); // the blob's edits are applied ...
    CHECK(rep.recoveryAvailable); // ... and the newer mirror is offered
    CHECK((rep.reasons & kRecoveryMirrorNewer) != 0);
    CHECK(core.recoveryAvailable());
    CHECK(opsOf(*core.snapshot(), "mod-1") == 1);
    const auto cand = core.recoveryCandidate();
    REQUIRE(cand);
    CHECK(cand->revision == 9);
    CHECK(opsOf(*cand, "mod-1") == 4);

    // Accepting brings back the mirror's edits.
    REQUIRE(core.acceptRecovery());
    CHECK_FALSE(core.recoveryAvailable());
    CHECK(opsOf(*core.snapshot(), "mod-1") == 4);

    SECTION("a blob that does not decode keeps the live edits and offers recovery")
    {
        core.corruptNextStore(); // HVDA_DEBUG_CORRUPT_NEXT_STORE path
        const auto bad = core.store();
        CHECK(decode(bad).status == DecodeStatus::ChecksumMismatch);
        const RestoreReport r2 = core.restore(bad.data(), bad.size(), {});
        CHECK_FALSE(r2.applied);
        CHECK(r2.recoveryAvailable);
        CHECK((r2.reasons & kRecoveryDecodeFailed) != 0);
        CHECK(opsOf(*core.snapshot(), "mod-1") == 4); // never dropped
        // The flag is one-shot: the next store is intact again.
        CHECK(decode(core.store()).status == DecodeStatus::Ok);
    }
}

TEST_CASE("doc_controller_hash_mismatch_never_drops: a changed source keeps its edits, is flagged and offers recovery",
          "[plugin]")
{
    auto original = phrase(48000.0, 220.0, 330.0);
    auto changed = phrase(48000.0, 247.0, 370.0); // same length, different content
    REQUIRE(original->frames() == changed->frames());

    std::vector<uint8_t> blob;
    {
        ControllerCore core({});
        core.sourceCreated(descFor("src", *original));
        core.modificationCreated("mod", "src", std::nullopt);
        load(core, "src", original);
        REQUIRE(core.sourceStatus("src").hashKnown);
        core.applyEdit("mod", setNote({6000, 20000}, 200.0f));
        blob = core.store();
        const auto st = decode(blob);
        REQUIRE(st.state);
        REQUIRE(st.state->sourceHashes.size() == 1);
        CHECK(st.state->sourceHashes[0].second == contentHash(*original));
    }

    SECTION("restore before sample access: hashes are compared later, on the worker")
    {
        ControllerCore core({});
        core.sourceCreated(descFor("src", *changed));
        core.modificationCreated("mod", "src", std::nullopt);
        const RestoreReport rep = core.restore(blob.data(), blob.size(), {});
        CHECK(rep.applied);
        CHECK_FALSE(rep.recoveryAvailable);
        // Restore itself never reads or hashes samples.
        CHECK_FALSE(core.sourceStatus("src").hashKnown);
        CHECK(core.sourceStatus("src").loads == 0);
        auto reader = load(core, "src", changed);
        const SourceStatus s = core.sourceStatus("src");
        CHECK(s.hashKnown);
        CHECK(s.hashMismatch);
        CHECK(core.recoveryAvailable());
        CHECK((core.recoveryReasons() & kRecoveryHashMismatch) != 0);
        CHECK(opsOf(*core.snapshot(), "mod") == 1); // kept
        // Re-storing keeps the edits too (and now records the actual content hash).
        const auto again = decode(core.store());
        REQUIRE(again.state);
        CHECK(opsOf(*again.state, "mod") == 1);
    }
    SECTION("restore after the hash is known compares immediately")
    {
        ControllerCore core({});
        core.sourceCreated(descFor("src", *changed));
        core.modificationCreated("mod", "src", std::nullopt);
        auto reader = load(core, "src", changed);
        const RestoreReport rep = core.restore(blob.data(), blob.size(), {});
        CHECK(rep.applied);
        CHECK(rep.recoveryAvailable);
        CHECK((rep.reasons & kRecoveryHashMismatch) != 0);
        CHECK(opsOf(*core.snapshot(), "mod") == 1);
    }
    SECTION("the same content does not flag")
    {
        ControllerCore core({});
        core.sourceCreated(descFor("src", *original));
        core.modificationCreated("mod", "src", std::nullopt);
        core.restore(blob.data(), blob.size(), {});
        auto reader = load(core, "src", original);
        CHECK_FALSE(core.sourceStatus("src").hashMismatch);
        CHECK_FALSE(core.recoveryAvailable());
    }
}

TEST_CASE("doc_controller_store_during_edits_tsan: 4 edit threads, 1000 stores; every blob decodes, revision monotonic",
          "[plugin][tsan]")
{
    TempDir dir;
    ControllerCore::Config cfg;
    cfg.mirrorRoot = dir.path;
    cfg.mirrorDebounce = 1ms;
    cfg.renderWorkers = 3;
    // A cheap deterministic render so the shared pool is busy without slowing sanitizer runs.
    cfg.renderOverride = [](const RenderJobInputs& in, const RenderRegion& r, AudioBuffer& out) {
        const AudioBuffer& a = *in.source->audio;
        out.sampleRate = a.sampleRate;
        out.channels = a.channels;
        out.data.assign(a.data.size(), {});
        for (size_t c = 0; c < a.data.size(); ++c)
            out.data[c].assign(a.data[c].begin() + r.start, a.data[c].begin() + r.end);
    };
    ControllerCore core(cfg);
    auto audio = phrase(48000.0, 220.0, 330.0, 0.25);
    std::vector<std::shared_ptr<FakeReader>> readers;
    for (int t = 0; t < 4; ++t)
    {
        const std::string src = "src-" + std::to_string(t), mod = "mod-" + std::to_string(t);
        core.sourceCreated(descFor(src, *audio));
        core.modificationCreated(mod, src, std::nullopt);
        readers.push_back(std::make_shared<FakeReader>(audio));
        core.sampleAccessChanged(src, true, readers.back()); // analysis runs concurrently with everything below
    }

    std::atomic<bool> stop{false};
    std::vector<std::thread> editors;
    const int64_t len = static_cast<int64_t>(audio->frames());
    for (int t = 0; t < 4; ++t)
        editors.emplace_back([&, t] {
            const std::string mod = "mod-" + std::to_string(t);
            uint32_t x = 12345u + static_cast<uint32_t>(t);
            // Bounded op count: each edit re-derives the modification's pitch map (O(edits)).
            for (int i = 0; i < 600 && !stop.load(); ++i)
            {
                x = x * 1664525u + 1013904223u;
                const int64_t a = static_cast<int64_t>(x % static_cast<uint32_t>(len - 2000));
                if (i % 7 == 6)
                    core.undo(mod);
                else if (i % 11 == 10)
                    core.redo(mod);
                else
                    core.applyEdit(mod, setNote({a, a + 1500}, static_cast<float>(static_cast<int>(x % 400) - 200)));
            }
        });
    std::thread messageThread([&] {
        while (!stop.load())
        {
            core.tick();
            std::this_thread::sleep_for(1ms);
        }
    });

    uint64_t lastRev = 0;
    int bad = 0, nonMonotonic = 0;
    for (int i = 0; i < 1000; ++i)
    {
        const auto blob = core.store();
        const DecodeResult r = decode(blob);
        if (r.status != DecodeStatus::Ok || !r.state)
        {
            ++bad;
            continue;
        }
        if (r.state->revision < lastRev)
            ++nonMonotonic;
        lastRev = r.state->revision;
    }
    stop.store(true);
    for (auto& t : editors)
        t.join();
    messageThread.join();
    CHECK(bad == 0);
    CHECK(nonMonotonic == 0);
    CHECK(lastRev > 0);
    CHECK(core.renderPool().workers() == 3); // one shared pool, not workers x modifications
}

TEST_CASE("doc_controller_store_20_tracks_under_load: store p99 < 50 ms with 20 edited tracks (local perf run)",
          "[plugin][perf]")
{
#if defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
    SKIP("perf budget is only meaningful in an optimised, unsanitised build");
#endif
#endif
#ifndef NDEBUG
    SKIP("perf budget is only meaningful in an optimised build");
#endif
    ControllerCore::Config cfg;
    cfg.renderWorkers = 4;
    cfg.renderOverride = [](const RenderJobInputs& in, const RenderRegion& r, AudioBuffer& out) {
        const AudioBuffer& a = *in.source->audio;
        out.sampleRate = a.sampleRate;
        out.channels = a.channels;
        out.data.assign(a.data.size(), {});
        for (size_t c = 0; c < a.data.size(); ++c)
        {
            out.data[c].assign(a.data[c].begin() + r.start, a.data[c].begin() + r.end);
            for (int rep = 0; rep < 20; ++rep) // busy work: keep the pool loaded
                for (auto& v : out.data[c])
                    v = std::sin(v) * 0.999f + 0.001f * v;
        }
    };
    ControllerCore core(cfg);
    auto audio = phrase(48000.0);
    const int64_t len = static_cast<int64_t>(audio->frames());
    std::vector<std::shared_ptr<FakeReader>> readers;
    for (int t = 0; t < 20; ++t)
    {
        const std::string src = "src-" + std::to_string(t), mod = "mod-" + std::to_string(t);
        core.sourceCreated(descFor(src, *audio));
        core.modificationCreated(mod, src, std::nullopt);
        for (int e = 0; e < 200; ++e) // 200 edits per track
        {
            const int64_t a = (e * 997) % (len - 2000);
            core.applyEdit(mod, setNote({a, a + 1500}, static_cast<float>(e % 300)));
        }
        readers.push_back(std::make_shared<FakeReader>(audio));
        core.sampleAccessChanged(src, true, readers.back());
    }
    std::atomic<bool> stop{false};
    std::vector<std::thread> editors;
    for (int t = 0; t < 4; ++t)
        editors.emplace_back([&, t] {
            int i = 0;
            while (!stop.load())
            {
                const std::string mod = "mod-" + std::to_string((t * 5 + i) % 20);
                const int64_t a = (i * 7919) % (len - 2000);
                core.applyEdit(mod, setNote({a, a + 1500}, static_cast<float>(i % 200)));
                ++i;
                std::this_thread::sleep_for(200us);
            }
        });
    std::vector<double> ms;
    for (int i = 0; i < 300; ++i)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const auto blob = core.store();
        const auto t1 = std::chrono::steady_clock::now();
        REQUIRE(!blob.empty());
        ms.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
    }
    stop.store(true);
    for (auto& t : editors)
        t.join();
    std::sort(ms.begin(), ms.end());
    const double p99 = ms[static_cast<size_t>(0.99 * static_cast<double>(ms.size() - 1))];
    INFO("store p50 " << ms[ms.size() / 2] << " ms, p99 " << p99 << " ms");
    CHECK(p99 < 50.0);
}

TEST_CASE("doc_controller_source_changed_rerequests: a host content change re-reads, re-hashes and re-analyses (#30)",
          "[plugin]")
{
    auto a = phrase(48000.0, 220.0, 330.0);
    auto b = phrase(48000.0, 262.0, 392.0);
    ControllerCore core({});
    core.sourceCreated(descFor("src", *a));
    auto mod = core.modificationCreated("mod", "src", std::nullopt);
    auto reader = load(core, "src", a);
    const SourceStatus s1 = core.sourceStatus("src");
    REQUIRE(s1.state == AnalysisState::Ready);
    REQUIRE(s1.loads == 1);
    const int readsBefore = reader->reads.load();
    const auto notesA = core.notesFor("mod");
    REQUIRE_FALSE(notesA.empty());
    core.applyEdit("mod", setNote(notesA[0].range, 100.0f));

    // The host swaps the samples (e.g. a destructive edit) and tells the controller.
    reader->setAudio(b);
    core.sourceContentChanged("src");
    {
        // Until the re-read lands, nothing stale plays.
        RegionRenderer rr;
        rr.prepare(256, 1);
        std::vector<float> out(256, 0.0f);
        float* p = out.data();
        const RegionTiming t{48000.0, 0, 1000000, 0.0};
        const bool ok = rr.render(*mod, t, 0, 256, &p, 1, false);
        // Either silence (not reloaded yet) or the new content (reload already finished).
        if (ok)
            for (int i = 0; i < 256; ++i)
                CHECK(out[static_cast<size_t>(i)] == b->data[0][static_cast<size_t>(i)]);
    }
    REQUIRE(core.waitForAnalysisIdle(kWait));
    const SourceStatus s2 = core.sourceStatus("src");
    CHECK(s2.state == AnalysisState::Ready);
    CHECK(s2.loads == 2);
    CHECK(reader->reads.load() > readsBefore); // re-requested from the host
    CHECK_FALSE(s2.hashMismatch); // an announced change is not a mismatch
    CHECK_FALSE(core.recoveryAvailable());
    CHECK(opsOf(*core.snapshot(), "mod") == 1); // edits survive the content change
    const auto st = decode(core.store());
    REQUIRE(st.state);
    REQUIRE(st.state->sourceHashes.size() == 1);
    CHECK(st.state->sourceHashes[0].second == contentHash(*b));

    // Access withdrawn and restored: no re-read needed once loaded.
    core.sampleAccessChanged("src", false, nullptr);
    core.sampleAccessChanged("src", true, reader);
    REQUIRE(core.waitForAnalysisIdle(kWait));
    CHECK(core.sourceStatus("src").loads == 2);
}

TEST_CASE("doc_controller_auto_analyses_on_access: inserting is the whole setup (No-record rule)", "[plugin]")
{
    auto audio = phrase(48000.0);
    std::vector<std::string> events;
    std::mutex evMu;
    ControllerCore::Config cfg;
    cfg.onSourceStatus = [&](const std::string& id) {
        std::lock_guard<std::mutex> lk(evMu);
        events.push_back(id);
    };
    ControllerCore core(cfg);
    core.sourceCreated(descFor("take-1", *audio));
    core.modificationCreated("m1", "take-1", std::nullopt);
    CHECK(core.sourceStatus("take-1").state == AnalysisState::WaitingForAccess);
    auto r1 = load(core, "take-1", audio);
    CHECK(core.sourceStatus("take-1").state == AnalysisState::Ready);
    CHECK_FALSE(core.notesFor("m1").empty()); // notes exist without any user action
    // A new (comped) take arriving later is picked up the same way.
    core.sourceCreated(descFor("take-2", *audio));
    core.modificationCreated("m2", "take-2", std::nullopt);
    auto r2 = load(core, "take-2", audio);
    CHECK_FALSE(core.notesFor("m2").empty());
    std::lock_guard<std::mutex> lk(evMu);
    CHECK(std::count(events.begin(), events.end(), "take-2") >= 2); // progress was reported per source
}

TEST_CASE("doc_controller_access_withdrawn_mid_read: reading stops and resumes on re-enable", "[plugin]")
{
    // A reader that blocks inside read() until released, so access can be withdrawn mid-read.
    struct GatedReader : FakeReader
    {
        using FakeReader::FakeReader;
        std::mutex m;
        std::condition_variable cv;
        bool open = false;
        std::atomic<bool> entered{false};
        bool read(int64_t s, int64_t n, float* const* out, int ch) override
        {
            entered.store(true);
            std::unique_lock<std::mutex> lk(m);
            cv.wait(lk, [&] { return open; });
            return FakeReader::read(s, n, out, ch);
        }
    };
    auto audio = phrase(48000.0);
    ControllerCore::Config cfg;
    cfg.readChunkFrames = 4096;
    ControllerCore core(cfg);
    core.sourceCreated(descFor("src", *audio));
    core.modificationCreated("mod", "src", std::nullopt);
    auto gated = std::make_shared<GatedReader>(audio);
    core.sampleAccessChanged("src", true, gated);
    while (!gated->entered.load())
        std::this_thread::sleep_for(1ms);
    std::thread releaser([&] {
        std::this_thread::sleep_for(20ms);
        std::lock_guard<std::mutex> lk(gated->m);
        gated->open = true;
        gated->cv.notify_all();
    });
    core.sampleAccessChanged("src", false, nullptr); // returns only after the in-flight read returned
    releaser.join();
    const int readsAtWithdraw = gated->reads.load();
    REQUIRE(core.waitForAnalysisIdle(kWait));
    CHECK(core.sourceStatus("src").state == AnalysisState::WaitingForAccess);
    CHECK(gated->reads.load() == readsAtWithdraw); // never read after withdrawal returned
    auto reader = load(core, "src", audio);
    CHECK(core.sourceStatus("src").state == AnalysisState::Ready);
}

TEST_CASE("doc_controller_restore_into_one_clone_rerenders_the_takes_sharing_its_edits", "[plugin]")
{
    auto audio = phrase(48000.0);
    const SampleRange vowel{6000, 20000};
    std::vector<uint8_t> blob;
    {
        ControllerCore core({});
        core.sourceCreated(descFor("src", *audio));
        core.modificationCreated("mod", "src", std::nullopt);
        core.modificationCreated("clone", "src", std::string("mod"));
        core.applyEdit("mod", setNote(vowel, 300.0f));
        blob = core.store();
    }

    // Both takes are already loaded and analysed when the host restores only the clone.
    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    auto mod = core.modificationCreated("mod", "src", std::nullopt);
    core.modificationCreated("clone", "src", std::nullopt);
    load(core, "src", audio);
    RestoreMapping map;
    map.modification = [](const std::string& id) {
        return id == "clone" ? std::optional<std::string>(id) : std::nullopt;
    };
    REQUIRE(core.restore(blob.data(), blob.size(), map).applied);
    CHECK(core.editSnapshot("mod").noteEdits.size() == 1); // shared with the clone

    REQUIRE(core.waitForRender(*mod, vowel.start, vowel.end, kWait));
    std::vector<float> out(static_cast<size_t>(vowel.end - vowel.start));
    REQUIRE(core.readOutputMono("mod", vowel.start, static_cast<int>(out.size()), out.data()));
    float diff = 0.0f;
    for (size_t i = 0; i < out.size(); ++i)
        diff = std::max(diff, std::fabs(out[i] - audio->data[0][static_cast<size_t>(vowel.start) + i]));
    CHECK(diff > 0.01f); // plays what it shows
}

TEST_CASE("doc_controller_restore_that_removes_an_edit_stops_playing_it", "[plugin]")
{
    auto audio = phrase(48000.0);
    const SampleRange vowel{6000, 20000};
    std::vector<uint8_t> editFree;
    {
        ControllerCore core({});
        core.sourceCreated(descFor("src", *audio));
        core.modificationCreated("mod", "src", std::nullopt);
        editFree = core.store();
    }

    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    auto mod = core.modificationCreated("mod", "src", std::nullopt);
    load(core, "src", audio);
    core.applyEdit("mod", setNote(vowel, 300.0f));
    REQUIRE(core.waitForRender(*mod, vowel.start, vowel.end, kWait));

    // The host puts an older, edit-free state back into the live document (undo, paste, import).
    REQUIRE(core.restore(editFree.data(), editFree.size(), {}).applied);
    CHECK(core.editSnapshot("mod").noteEdits.empty());

    REQUIRE(core.waitForRender(*mod, vowel.start, vowel.end, kWait));
    std::vector<float> out(static_cast<size_t>(vowel.end - vowel.start));
    REQUIRE(core.readOutputMono("mod", vowel.start, static_cast<int>(out.size()), out.data()));
    float diff = 0.0f;
    for (size_t i = 0; i < out.size(); ++i)
        diff = std::max(diff, std::fabs(out[i] - audio->data[0][static_cast<size_t>(vowel.start) + i]));
    CHECK(diff < 1e-3f); // plays what it shows: the unedited take
}

namespace
{
struct FailingReader : plugin::SourceReader
{
    bool read(int64_t, int64_t, float* const*, int) override { return false; }
};
} // namespace

TEST_CASE("doc_controller_failed_analysis_is_a_failed_bounce_wait_only_for_an_edited_take", "[plugin]")
{
    auto audio = phrase(48000.0);
    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    auto edited = core.modificationCreated("edited", "src", std::nullopt);
    auto plain = core.modificationCreated("plain", "src", std::nullopt);
    core.applyEdit("edited", setNote({6000, 20000}, 300.0f));
    core.sampleAccessChanged("src", true, std::make_shared<FailingReader>());
    REQUIRE(core.waitForAnalysisIdle(kWait));
    REQUIRE(core.sourceStatus("src").state == AnalysisState::Failed);

    // The edit can never be rendered: the bounce passes the take through unedited and must say so.
    CHECK_FALSE(core.waitForRender(*edited, 6000, 20000, std::chrono::milliseconds(0)));
    // Without edits the unprocessed audio is exactly right.
    CHECK(core.waitForRender(*plain, 6000, 20000, std::chrono::milliseconds(0)));
}
