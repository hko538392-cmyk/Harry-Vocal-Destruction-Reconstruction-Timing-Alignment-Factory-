#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "FakeHost.h"

#include <hvda/persist/FileSystem.h>
#include <hvda/persist/SessionMirror.h>
#include <hvda/persist/StateCodec.h>

#include <algorithm>
#include <chrono>

// Restore / recovery data integrity (task-14 fix round 1: I5, M8, M9, M10).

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

void load(ControllerCore& core, const std::string& id, std::shared_ptr<const AudioBuffer> audio)
{
    core.sampleAccessChanged(id, true, std::make_shared<FakeReader>(std::move(audio)));
    REQUIRE(core.waitForAnalysisIdle(kWait));
}

/// A blob (rev 5, one edit) and a newer crash mirror (rev 9, four edits) for one session key.
struct MirrorFixture
{
    TempDir dir;
    std::array<uint8_t, 16> key{9, 8, 7, 6, 5, 4, 3, 2, 1, 1, 2, 3, 4, 5, 6, 7};
    std::vector<uint8_t> blob;

    MirrorFixture(const std::string& modId, const std::string& srcId)
    {
        SessionState blobState;
        blobState.schemaVersion = kSchemaVersion;
        blobState.revision = 5;
        blobState.sessionKey = key;
        EditList one;
        one.append(setNote({100, 900}, 120.0f));
        blobState.modifications.push_back({modId, srcId, "g1", one});
        SessionState mirrorState = blobState;
        mirrorState.revision = 9;
        EditList four;
        for (int i = 0; i < 4; ++i)
            four.append(setNote({100 + 1000 * i, 900 + 1000 * i}, 50.0f * static_cast<float>(i + 1)));
        mirrorState.modifications[0].edits = four;
        PosixFileSystem fs;
        SteadyClock clock;
        SessionMirror mirror(dir.path, fs, clock);
        mirror.noteChanged(mirrorState);
        mirror.flushNow();
        blob = encode(blobState);
    }
    ControllerCore::Config config() const
    {
        ControllerCore::Config cfg;
        cfg.mirrorRoot = dir.path;
        return cfg;
    }
};

/// An ARA restore filter mapping exactly one archived modification and source to live ones.
RestoreMapping mapOnly(std::string archivedMod, std::string liveMod, std::string archivedSrc, std::string liveSrc)
{
    RestoreMapping map;
    map.filtered = true;
    map.modification = [=](const std::string& id) -> std::optional<std::string> {
        if (id == archivedMod)
            return liveMod;
        return std::nullopt;
    };
    map.source = [=](const std::string& id) -> std::optional<std::string> {
        if (id == archivedSrc)
            return liveSrc;
        return std::nullopt;
    };
    return map;
}
} // namespace

TEST_CASE("doc_controller_filtered_restore_keeps_session_key: only an unfiltered restore adopts the blob's key",
          "[plugin]")
{
    auto audio = phrase(48000.0);
    SessionState other;
    other.schemaVersion = kSchemaVersion;
    other.revision = 3;
    other.sessionKey = {0xAA, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    other.modifications.push_back({"their-mod", "their-src", "g", EditList{}});
    const auto blob = encode(other);

    ControllerCore core({});
    core.sourceCreated(descFor("src", *audio));
    core.modificationCreated("mod", "src", std::nullopt);

    SECTION("before our own key exists: a filtered import leaves it unset, then it comes from our sources")
    {
        REQUIRE(core.restore(blob.data(), blob.size(), mapOnly("their-mod", "mod", "their-src", "src")).applied);
        CHECK_FALSE(core.sessionKey().has_value());
        load(core, "src", audio);
        REQUIRE(core.sessionKey().has_value());
        CHECK(*core.sessionKey() != other.sessionKey);
    }
    SECTION("with our key: a filtered import keeps it")
    {
        load(core, "src", audio);
        const auto ours = core.sessionKey();
        REQUIRE(ours);
        REQUIRE(core.restore(blob.data(), blob.size(), mapOnly("their-mod", "mod", "their-src", "src")).applied);
        CHECK(core.sessionKey() == ours);
    }
    SECTION("an unfiltered restore (the document's own blob) adopts it")
    {
        REQUIRE(core.restore(blob.data(), blob.size(), {}).applied);
        CHECK(core.sessionKey() == std::optional<std::array<uint8_t, 16>>(other.sessionKey));
    }
}

TEST_CASE("doc_controller_recovery_uses_restore_mapping: accepting recovery after a remapped restore", "[plugin]")
{
    MirrorFixture fx("mod-arch", "src-arch");
    ControllerCore core(fx.config());
    auto audio = phrase(48000.0);
    core.sourceCreated(descFor("src-live", *audio));
    core.modificationCreated("mod-live", "src-live", std::nullopt);

    SECTION("the candidate goes through the same archive-id mapping")
    {
        const RestoreReport rep =
            core.restore(fx.blob.data(), fx.blob.size(), mapOnly("mod-arch", "mod-live", "src-arch", "src-live"));
        REQUIRE(rep.applied);
        REQUIRE((rep.reasons & kRecoveryMirrorNewer) != 0);
        CHECK(opsOf(*core.snapshot(), "mod-live") == 1);
        REQUIRE(core.acceptRecovery());
        const auto st = core.snapshot();
        CHECK(opsOf(*st, "mod-live") == 4); // the mirror's edits landed on the live modification
        CHECK_FALSE(hasMod(*st, "mod-arch"));
        for (const auto& m : st->modifications)
            CHECK(m.sourcePersistentId == "src-live");
        CHECK_FALSE(core.recoveryAvailable());
    }
    SECTION("nothing maps to a live modification: failure, offer kept, nothing changed")
    {
        RestoreMapping none = mapOnly("mod-arch", "mod-live", "src-arch", "src-live");
        none.modification = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
        const RestoreReport rep = core.restore(fx.blob.data(), fx.blob.size(), none);
        REQUIRE((rep.reasons & kRecoveryMirrorNewer) != 0);
        CHECK_FALSE(core.acceptRecovery());
        CHECK(core.recoveryAvailable());
        CHECK(opsOf(*core.snapshot(), "mod-live") == 0);
    }
}

TEST_CASE("doc_controller_restore_separate_id_namespaces: a source and a modification may share an archived id",
          "[plugin]")
{
    SessionState st;
    st.schemaVersion = kSchemaVersion;
    st.revision = 2;
    EditList l;
    l.append(setNote({100, 900}, 120.0f));
    st.modifications.push_back({"1", "1", "g", l}); // modification "1" of source "1"
    const auto blob = encode(st);

    auto audio = phrase(48000.0);
    ControllerCore core({});
    core.sourceCreated(descFor("src-live", *audio));
    core.modificationCreated("mod-live", "src-live", std::nullopt);
    REQUIRE(core.restore(blob.data(), blob.size(), mapOnly("1", "mod-live", "1", "src-live")).applied);
    const auto snap = core.snapshot();
    REQUIRE(snap);
    REQUIRE(snap->modifications.size() == 1);
    CHECK(snap->modifications[0].modPersistentId == "mod-live");
    CHECK(snap->modifications[0].sourcePersistentId == "src-live"); // not "mod-live"
    CHECK(opsOf(*snap, "mod-live") == 1);
}

TEST_CASE("doc_controller_recovery_not_reoffered: after dismiss or accept, save-and-reopen offers nothing", "[plugin]")
{
    MirrorFixture fx("mod-1", "src-A");
    auto audio = phrase(48000.0);
    const auto open = [&](ControllerCore& core, const std::vector<uint8_t>& blob) {
        core.sourceCreated(descFor("src-A", *audio));
        core.modificationCreated("mod-1", "src-A", std::nullopt);
        return core.restore(blob.data(), blob.size(), {});
    };
    const bool accept = GENERATE(false, true);
    INFO((accept ? "accept" : "dismiss"));
    std::vector<uint8_t> saved;
    {
        ControllerCore core(fx.config());
        REQUIRE(open(core, fx.blob).recoveryAvailable);
        if (accept)
            REQUIRE(core.acceptRecovery());
        else
            core.dismissRecovery();
        saved = core.store(); // saved without any further edit
        const auto st = decode(saved).state;
        REQUIRE(st);
        CHECK(st->revision > 9); // past the mirror's revision
    }
    ControllerCore reopened(fx.config());
    const RestoreReport rep = open(reopened, saved);
    CHECK(rep.applied);
    CHECK_FALSE(rep.recoveryAvailable);
    CHECK_FALSE(reopened.recoveryAvailable());
    CHECK(opsOf(*reopened.snapshot(), "mod-1") == (accept ? 4u : 1u));
}

TEST_CASE("doc_controller_close_keeps_mirrored_edits: closing a document is not a newer, empty state", "[plugin]")
{
    TempDir dir;
    ControllerCore::Config cfg;
    cfg.mirrorRoot = dir.path;
    auto audio = phrase(48000.0);
    const bool alreadyMirrored = GENERATE(false, true);
    INFO((alreadyMirrored ? "edit already mirrored" : "edit not yet mirrored"));

    std::vector<uint8_t> saved;
    {
        ControllerCore core(cfg);
        core.sourceCreated(descFor("src", *audio));
        core.modificationCreated("mod-1", "src", std::nullopt);
        core.modificationCreated("mod-2", "src", std::nullopt);
        load(core, "src", audio);
        core.applyEdit("mod-1", setNote({6000, 20000}, 100.0f));
        saved = core.store();
        if (alreadyMirrored)
            core.flushMirror();
        // An ARA host empties the document before it destroys the controller.
        core.modificationDestroyed("mod-1");
        core.modificationDestroyed("mod-2");
        core.sourceDestroyed("src");
    }

    PosixFileSystem fs;
    SteadyClock clock;
    const SessionMirror mirror(dir.path, fs, clock);
    const auto mirrored = mirror.recover(decode(saved).state->sessionKey);
    REQUIRE(mirrored);
    CHECK(mirrored->modifications.size() == 2);
    CHECK(opsOf(*mirrored, "mod-1") == 1);

    ControllerCore reopened(cfg);
    reopened.sourceCreated(descFor("src", *audio));
    reopened.modificationCreated("mod-1", "src", std::nullopt);
    reopened.modificationCreated("mod-2", "src", std::nullopt);
    CHECK_FALSE(reopened.restore(saved.data(), saved.size(), {}).recoveryAvailable);
}

TEST_CASE("doc_controller_empty_mirror_not_offered: a mirror with nothing in it is not a recovery", "[plugin]")
{
    // Earlier builds wrote one of these on every close.
    MirrorFixture fx("mod-1", "src-A");
    SessionState empty;
    empty.schemaVersion = kSchemaVersion;
    empty.revision = 20;
    empty.sessionKey = fx.key;
    PosixFileSystem fs;
    SteadyClock clock;
    SessionMirror mirror(fx.dir.path, fs, clock);
    mirror.noteChanged(empty);
    mirror.flushNow();

    auto audio = phrase(48000.0);
    ControllerCore core(fx.config());
    core.sourceCreated(descFor("src-A", *audio));
    core.modificationCreated("mod-1", "src-A", std::nullopt);
    const RestoreReport rep = core.restore(fx.blob.data(), fx.blob.size(), {});
    CHECK(rep.applied);
    CHECK_FALSE(rep.recoveryAvailable);
    CHECK_FALSE(core.recoveryCandidate().has_value());
}

TEST_CASE("doc_controller_accept_recovery_replaces_edits_shared_with_a_clone", "[plugin]")
{
    // Two takes share one edit list. The saved project has 1 edit on it, the newer mirror 4.
    TempDir dir;
    const std::array<uint8_t, 16> key{4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5};
    SessionState blobState;
    blobState.schemaVersion = kSchemaVersion;
    blobState.revision = 5;
    blobState.sessionKey = key;
    EditList one, four;
    one.append(setNote({100, 900}, 120.0f));
    for (int i = 0; i < 4; ++i)
        four.append(setNote({100 + 1000 * i, 900 + 1000 * i}, 50.0f * static_cast<float>(i + 1)));
    blobState.modifications.push_back({"mod-a", "src", "g1", one});
    blobState.modifications.push_back({"mod-b", "src", "g1", one});
    SessionState mirrorState = blobState;
    mirrorState.revision = 9;
    mirrorState.modifications[0].edits = four;
    mirrorState.modifications[1].edits = four;
    {
        PosixFileSystem fs;
        SteadyClock clock;
        SessionMirror mirror(dir.path, fs, clock);
        mirror.noteChanged(mirrorState);
        mirror.flushNow();
    }
    const auto blob = encode(blobState);

    ControllerCore::Config cfg;
    cfg.mirrorRoot = dir.path;
    ControllerCore core(cfg);
    auto audio = phrase(48000.0);
    core.sourceCreated(descFor("src", *audio));
    core.modificationCreated("mod-a", "src", std::nullopt);
    core.modificationCreated("mod-b", "src", std::string("mod-a"));
    REQUIRE(core.restore(blob.data(), blob.size(), {}).recoveryAvailable);
    REQUIRE(opsOf(*core.snapshot(), "mod-a") == 1);

    REQUIRE(core.acceptRecovery());
    const auto st = core.snapshot();
    CHECK(opsOf(*st, "mod-a") == 4);
    CHECK(opsOf(*st, "mod-b") == 4);
    CHECK_FALSE(core.recoveryAvailable());
}

TEST_CASE("doc_controller_unreadable_blob_offers_the_mirror: the session key comes from the sources", "[plugin]")
{
    TempDir dir;
    ControllerCore::Config cfg;
    cfg.mirrorRoot = dir.path;
    auto audio = phrase(48000.0);

    std::vector<uint8_t> blob;
    {
        ControllerCore core(cfg);
        core.sourceCreated(descFor("src", *audio));
        core.modificationCreated("mod-1", "src", std::nullopt);
        load(core, "src", audio);
        core.applyEdit("mod-1", setNote({6000, 20000}, 100.0f));
        core.corruptNextStore();
        blob = core.store();
        core.flushMirror();
    }

    ControllerCore core(cfg);
    core.sourceCreated(descFor("src", *audio));
    core.modificationCreated("mod-1", "src", std::nullopt);
    const RestoreReport rep = core.restore(blob.data(), blob.size(), {});
    REQUIRE((rep.reasons & kRecoveryDecodeFailed) != 0);
    CHECK(opsOf(*core.snapshot(), "mod-1") == 0);

    load(core, "src", audio); // the key is known once the source is hashed
    core.tick();
    REQUIRE(core.recoveryCandidate().has_value());
    REQUIRE(core.acceptRecovery());
    CHECK(opsOf(*core.snapshot(), "mod-1") == 1);
    CHECK_FALSE(core.recoveryAvailable());
}

TEST_CASE("doc_controller_dismissed_unreadable_blob_offer_does_not_return", "[plugin]")
{
    TempDir dir;
    ControllerCore::Config cfg;
    cfg.mirrorRoot = dir.path;
    auto audio = phrase(48000.0);
    std::vector<uint8_t> blob;
    {
        ControllerCore core(cfg);
        core.sourceCreated(descFor("src", *audio));
        core.modificationCreated("mod-1", "src", std::nullopt);
        load(core, "src", audio);
        core.applyEdit("mod-1", setNote({6000, 20000}, 100.0f));
        core.corruptNextStore();
        blob = core.store();
        core.flushMirror();
    }

    ControllerCore core(cfg);
    core.sourceCreated(descFor("src", *audio));
    core.modificationCreated("mod-1", "src", std::nullopt);
    REQUIRE((core.restore(blob.data(), blob.size(), {}).reasons & kRecoveryDecodeFailed) != 0);
    core.dismissRecovery(); // before the sources are hashed: nothing to restore from yet
    load(core, "src", audio);
    core.tick();
    CHECK_FALSE(core.recoveryCandidate().has_value());
    CHECK_FALSE(core.recoveryAvailable());
}

TEST_CASE("doc_controller_has_recovery_candidate_only_with_a_mirror_state", "[plugin]")
{
    MirrorFixture fx("mod-1", "src-A");
    auto audio = phrase(48000.0);
    ControllerCore core(fx.config());
    core.sourceCreated(descFor("src-A", *audio));
    core.modificationCreated("mod-1", "src-A", std::nullopt);
    CHECK_FALSE(core.hasRecoveryCandidate());
    REQUIRE(core.restore(fx.blob.data(), fx.blob.size(), {}).recoveryAvailable);
    CHECK(core.hasRecoveryCandidate());
    REQUIRE(core.acceptRecovery());
    CHECK_FALSE(core.hasRecoveryCandidate());

    ControllerCore unreadable({});
    const std::vector<uint8_t> junk(40, 0x5A);
    REQUIRE(unreadable.restore(junk.data(), junk.size(), {}).recoveryAvailable);
    CHECK_FALSE(unreadable.hasRecoveryCandidate()); // offered, but nothing to restore
}
