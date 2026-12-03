#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

#include <hvda/persist/StateCodec.h>
#include <hvda/plugin/AraShellAdapter.h>

#include <algorithm>
#include <chrono>

// The JUCE shell forwards every ARA model-graph callback to AraShellAdapter unchanged. These tests
// replay the ARA SDK 2.2 call sequences (ARA_Library/PlugIn/ARAPlug.cpp) against it, standing in for
// the ARA TestHost (unavailable with the Command Line Tools).

using namespace hvda;
using namespace hvda::plugin;
using namespace hvda::test;
using namespace std::chrono_literals;

namespace
{
constexpr auto kWait = 120000ms;

const ModificationState* modIn(const SessionState& st, const std::string& id)
{
    for (const auto& m : st.modifications)
        if (m.modPersistentId == id)
            return &m;
    return nullptr;
}

/// Stand-ins for ARA objects: only their addresses matter (the adapter keys by object).
struct FakeSource
{
    std::shared_ptr<const AudioBuffer> audio;
    std::shared_ptr<FakeReader> reader;
    bool access = false;
    AraShellAdapter::ReaderFactory factory()
    {
        return [this] { return std::static_pointer_cast<SourceReader>(reader); };
    }
};
struct FakeMod
{
};

/// ARA createAudioSource: doCreate, didUpdateAudioSourceProperties, didAddAudioSourceToDocument.
void createSource(AraShellAdapter& ara, FakeSource& s, const std::string& id)
{
    s.reader = std::make_shared<FakeReader>(s.audio);
    const SourceDesc d = descFor(id, *s.audio);
    ara.sourcePropertiesUpdated(&s, d, s.access, s.factory());
    ara.sourceAdded(&s, d, s.access, s.factory());
}

/// ARA createAudioModification: doCreate, didUpdateAudioModificationProperties, didAddAudioModificationToAudioSource.
void createMod(AraShellAdapter& ara, FakeMod& m, FakeSource& s, const std::string& id)
{
    ara.modificationCreated(&m, &s, nullptr);
    ara.modificationPropertiesUpdated(&m, id);
    ara.modificationAdded(&m, id);
}

/// ARA cloneAudioModification: doCreate(cloneOf), didUpdateAudioModificationProperties, and nothing else.
void cloneMod(AraShellAdapter& ara, FakeMod& m, FakeSource& s, FakeMod& of, const std::string& id)
{
    ara.modificationCreated(&m, &s, &of);
    ara.modificationPropertiesUpdated(&m, id);
}

void enableAccess(AraShellAdapter& ara, FakeSource& s)
{
    s.access = true;
    ara.sourceAccessEnabled(&s, s.factory());
}
} // namespace

TEST_CASE("shell_clone_registers: a cloned modification (no didAdd in ARA 2.2) is registered, shares edits and is stored",
          "[plugin]")
{
    ControllerCore core({});
    AraShellAdapter ara(core);
    FakeSource src;
    src.audio = phrase(48000.0);
    createSource(ara, src, "src");
    FakeMod a, b;
    createMod(ara, a, src, "mod-A");
    core.applyEdit("mod-A", setNote({4000, 9000}, 150.0f));

    cloneMod(ara, b, src, a, "mod-B");
    REQUIRE(ara.handle(&b) != nullptr);
    CHECK(ara.modificationId(&b) == "mod-B");
    CHECK(core.modificationCount() == 2);
    CHECK_FALSE(core.isPreservingSourceSignal("mod-B")); // took mod-A's edits

    // Take edits: an edit through the clone is seen by the original (one shared group).
    core.applyEdit("mod-B", setNote({12000, 16000}, -60.0f));
    const auto st = decode(core.store()).state;
    REQUIRE(st);
    const ModificationState* ma = modIn(*st, "mod-A");
    const ModificationState* mb = modIn(*st, "mod-B");
    REQUIRE(ma != nullptr);
    REQUIRE(mb != nullptr); // stored: before the fix the clone was unknown to the core and never archived
    CHECK(ma->sharedGroupId == mb->sharedGroupId);
    CHECK(mb->edits.ops().size() == 2);

    // The clone renders once the source is loaded (its handle gets render state like any modification).
    enableAccess(ara, src);
    REQUIRE(core.waitForRender(*ara.handle(&b), 0, 1, kWait));
    {
        auto g = ara.handle(&b)->acquire(); // a guard must not outlive its modification (as on the audio thread)
        CHECK(g);
    }

    // A clone of a clone, and the clone's destruction, go through the same path.
    FakeMod c;
    cloneMod(ara, c, src, b, "mod-C");
    CHECK(core.modificationCount() == 3);
    CHECK_FALSE(core.isPreservingSourceSignal("mod-C"));
    ara.modificationWillDestroy(&b);
    CHECK(core.modificationCount() == 2);
    CHECK_FALSE(core.isPreservingSourceSignal("mod-A")); // the group's edits outlive the destroyed member
}

TEST_CASE("shell_source_property_change: a name-only update keeps playing; a format change re-reads", "[plugin]")
{
    ControllerCore core({});
    AraShellAdapter ara(core);
    FakeSource src;
    src.audio = phrase(48000.0);
    createSource(ara, src, "src");
    FakeMod m;
    createMod(ara, m, src, "mod");
    enableAccess(ara, src);
    REQUIRE(core.waitForAnalysisIdle(kWait));
    REQUIRE(core.sourceStatus("src").state == AnalysisState::Ready);
    REQUIRE(core.sourceStatus("src").loads == 1);
    auto h = ara.handle(&m);

    SECTION("name only (same id, rate, channels, length): no re-read, no silence")
    {
        // didUpdateAudioSourceProperties for a rename carries the unchanged description.
        ara.sourcePropertiesUpdated(&src, descFor("src", *src.audio), true, src.factory());
        CHECK(core.sourceStatus("src").state == AnalysisState::Ready);
        CHECK(core.sourceStatus("src").audioLoaded);
        CHECK(h->acquire()); // still playing
        REQUIRE(core.waitForAnalysisIdle(kWait));
        CHECK(core.sourceStatus("src").loads == 1);
    }
    SECTION("length change: content change, re-read and re-analysed")
    {
        auto longer = phrase(48000.0, 220.0, 330.0, 0.6);
        REQUIRE(longer->frames() != src.audio->frames());
        src.reader->setAudio(longer);
        ara.sourcePropertiesUpdated(&src, descFor("src", *longer), true, src.factory());
        REQUIRE(core.waitForAnalysisIdle(kWait));
        const SourceStatus st = core.sourceStatus("src");
        CHECK(st.loads == 2);
        CHECK(st.state == AnalysisState::Ready);
        auto g = h->acquire();
        REQUIRE(g);
        CHECK(g->audio->frames() == longer->frames());
    }
    SECTION("sample-rate change: content change")
    {
        SourceDesc d = descFor("src", *src.audio);
        d.sampleRate = 44100.0;
        ara.sourcePropertiesUpdated(&src, d, true, src.factory());
        REQUIRE(core.waitForAnalysisIdle(kWait));
        CHECK(core.sourceStatus("src").loads == 2);
    }
}

TEST_CASE("shell_persistent_id_change: source and modification ids change, edits follow into stores and reloads",
          "[plugin]")
{
    std::vector<uint8_t> blob;
    {
        ControllerCore core({});
        AraShellAdapter ara(core);
        FakeSource src;
        src.audio = phrase(48000.0);
        createSource(ara, src, "src-old");
        FakeMod m, clone;
        createMod(ara, m, src, "mod-old");
        enableAccess(ara, src);
        REQUIRE(core.waitForAnalysisIdle(kWait));
        auto h = ara.handle(&m);
        core.applyEdit("mod-old", setNote({4000, 9000}, 150.0f));

        // ARA updateAudioSourceProperties / updateAudioModificationProperties with new persistent ids.
        ara.sourcePropertiesUpdated(&src, descFor("src-new", *src.audio), true, src.factory());
        ara.modificationPropertiesUpdated(&m, "mod-new");
        CHECK(ara.sourceId(&src) == "src-new");
        CHECK(ara.modificationId(&m) == "mod-new");
        CHECK(ara.handle(&m) == h); // same handle: playback is not interrupted
        CHECK(h->id() == "mod-new");
        CHECK(h->sourceId() == "src-new");
        CHECK(core.sourceStatus("src-new").state == AnalysisState::Ready); // samples and analysis followed
        CHECK(core.sourceStatus("src-new").loads == 1);
        CHECK(h->acquire());

        // Edits continue under the new id; a clone made now joins the same group.
        CHECK(core.applyEdit("mod-new", setNote({12000, 16000}, -60.0f)) != 0);
        CHECK(core.applyEdit("mod-old", setNote({1, 2}, 1.0f)) == 0); // the old id is gone
        cloneMod(ara, clone, src, m, "mod-clone");
        CHECK_FALSE(core.isPreservingSourceSignal("mod-clone"));

        blob = core.store();
        const auto st = decode(blob).state;
        REQUIRE(st);
        CHECK(modIn(*st, "mod-old") == nullptr);
        const ModificationState* mn = modIn(*st, "mod-new");
        REQUIRE(mn != nullptr);
        CHECK(mn->sourcePersistentId == "src-new");
        CHECK(mn->edits.ops().size() == 2);
        CHECK(std::any_of(st->sourceHashes.begin(), st->sourceHashes.end(),
                          [](const auto& p) { return p.first == "src-new"; })); // the hash follows too
    }
    // Reload: the host recreates the objects under the new ids and restores the blob.
    ControllerCore core({});
    AraShellAdapter ara(core);
    FakeSource src;
    src.audio = phrase(48000.0);
    createSource(ara, src, "src-new");
    FakeMod m, clone;
    createMod(ara, m, src, "mod-new");
    createMod(ara, clone, src, "mod-clone");
    const RestoreReport rep = core.restore(blob.data(), blob.size(), {});
    REQUIRE(rep.applied);
    const auto st = core.snapshot();
    REQUIRE(st);
    const ModificationState* mn = modIn(*st, "mod-new");
    REQUIRE(mn != nullptr);
    CHECK(mn->edits.ops().size() == 2); // edits survived the id change and the reload
    CHECK_FALSE(core.isPreservingSourceSignal("mod-clone"));
}
