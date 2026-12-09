#include <hvda/model/DocumentModel.h>
#include <hvda/model/SessionState.h>

#include <catch2/catch_test_macros.hpp>

using namespace hvda;

namespace
{
EditOp setNote(int64_t a, int64_t b, float cents)
{
    NoteEdit e;
    e.anchor = {a, b};
    e.pitchCents = cents;
    return {0, OpType::SetNote, e.anchor, encodeSetNote(e)};
}
const IdRemap identity = [](const std::string& s) { return s; };
} // namespace

TEST_CASE("docmodel_clone_shares_until_unique")
{
    DocumentModel m;
    m.onModificationCreated("A", "src", std::nullopt);
    m.onModificationCreated("B", "src", std::string("A"));
    REQUIRE(m.sharedGroupId("A") == m.sharedGroupId("B"));
    m.editsFor("A").append(setNote(0, 10, 5));
    REQUIRE(m.editsFor("B").ops().size() == 1); // take edits are shared

    m.makeUnique("B");
    REQUIRE(m.sharedGroupId("A") != m.sharedGroupId("B"));
    REQUIRE(m.editsFor("B").ops().size() == 1); // copied
    m.editsFor("B").append(setNote(10, 20, 7));
    REQUIRE(m.editsFor("A").ops().size() == 1);
    REQUIRE(m.editsFor("B").ops().size() == 2);

    m.onModificationCreated("C", "src", std::string("unknown"));
    REQUIRE(m.editsFor("C").ops().empty());
    REQUIRE(m.sharedGroupId("C") != m.sharedGroupId("A"));
}

TEST_CASE("docmodel_region_churn_is_out_of_scope")
{
    // Regions are not part of this model: destroying and recreating regions over a modification never
    // calls into it, so nothing changes. (Re-announcing a known modification is a no-op too.)
    DocumentModel m;
    m.onModificationCreated("A", "src", std::nullopt);
    m.editsFor("A").append(setNote(0, 10, 5));
    const SessionState before = m.snapshot();
    const uint64_t rev = m.revision();
    m.onModificationCreated("A", "src", std::nullopt);
    const SessionState after = m.snapshot();
    REQUIRE(m.revision() == rev);
    REQUIRE(after.revision == before.revision);
    REQUIRE(after.modifications.size() == 1);
    REQUIRE(after.modifications[0].edits.ops().size() == 1);
    REQUIRE(after.modifications[0].edits.ops()[0].payload == before.modifications[0].edits.ops()[0].payload);
}

TEST_CASE("docmodel_destroyed_clone_leaves_group_edits")
{
    DocumentModel m;
    m.onModificationCreated("A", "src", std::nullopt);
    m.editsFor("A").append(setNote(0, 10, 5));
    m.onModificationCreated("B", "src", std::string("A"));
    m.onModificationDestroyed("A");
    REQUIRE_FALSE(m.contains("A"));
    REQUIRE(m.editsFor("B").ops().size() == 1);
    m.onModificationDestroyed("nonexistent");
}

TEST_CASE("docmodel_host_undo_of_delete_restores_edits")
{
    DocumentModel m;
    m.onModificationCreated("A", "src", std::nullopt);
    m.editsFor("A").append(setNote(0, 10, 5));
    m.editsFor("A").append(setNote(10, 20, 6));
    const SessionState saved = m.snapshot();
    m.onModificationDestroyed("A");
    REQUIRE_FALSE(m.contains("A"));
    m.restore(saved, identity, [](const std::string& id) { return id == "A"; });
    REQUIRE(m.contains("A"));
    REQUIRE(m.sourceId("A") == "src");
    REQUIRE(m.editsFor("A").ops().size() == 2);
}

TEST_CASE("docmodel_restore_remaps_ids")
{
    DocumentModel m;
    m.onModificationCreated("oldA", "oldSrc", std::nullopt);
    m.onModificationCreated("oldB", "oldSrc", std::string("oldA"));
    m.editsFor("oldA").append(setNote(0, 10, 5));
    m.editsFor("oldA").append(setNote(10, 20, 6));
    const uint64_t rev = m.revision();
    SessionState s = m.snapshot();
    REQUIRE(s.schemaVersion == DocumentModel::kSchemaVersion);
    REQUIRE(s.revision == rev);
    REQUIRE(s.modifications.size() == 2);

    DocumentModel n;
    n.onModificationCreated("stale", "x", std::nullopt); // replaced by a full restore
    n.restore(s, [](const std::string& id) { return "new-" + id; });
    REQUIRE_FALSE(n.contains("stale"));
    REQUIRE(n.contains("new-oldA"));
    REQUIRE(n.contains("new-oldB"));
    REQUIRE(n.sourceId("new-oldA") == "new-oldSrc");
    REQUIRE(n.editsFor("new-oldA").ops().size() == 2);
    REQUIRE(n.sharedGroupId("new-oldA") == n.sharedGroupId("new-oldB"));
    n.editsFor("new-oldA").append(setNote(20, 30, 1));
    REQUIRE(n.editsFor("new-oldB").ops().size() == 3); // still shared after restore
    REQUIRE(n.revision() > rev);

    DocumentModel p;
    p.restore(s, identity);
    REQUIRE(p.revision() == rev);
    p.editsFor("oldA").undo(); // copies are independent of the snapshot
    REQUIRE(s.modifications[0].edits.ops().size() == 2);
}

TEST_CASE("docmodel_partial_restore_filter")
{
    DocumentModel m;
    m.onModificationCreated("A", "src", std::nullopt);
    m.onModificationCreated("B", "src", std::nullopt);
    m.editsFor("A").append(setNote(0, 10, 1));
    m.editsFor("B").append(setNote(0, 10, 2));
    SessionState saved = m.snapshot();

    // The document moves on; then the host restores only B.
    m.editsFor("A").append(setNote(10, 20, 3));
    m.editsFor("B").append(setNote(10, 20, 4));
    m.onModificationCreated("C", "src", std::nullopt);
    m.restore(saved, identity, [](const std::string& id) { return id == "B"; });

    REQUIRE(m.editsFor("A").ops().size() == 2); // untouched
    REQUIRE(m.editsFor("B").ops().size() == 1); // rolled back
    REQUIRE(m.contains("C"));                   // untouched

    // Filtered modifications that do not exist yet are added (through the remap).
    DocumentModel fresh;
    fresh.restore(saved, [](const std::string& id) { return id + "'"; }, [](const std::string& id) { return id == "A"; });
    REQUIRE(fresh.contains("A'"));
    REQUIRE_FALSE(fresh.contains("B'"));
    REQUIRE(fresh.editsFor("A'").ops().size() == 1);
}

TEST_CASE("docmodel_partial_restore_keeps_live_group_edits")
{
    DocumentModel m;
    m.onModificationCreated("A", "src", std::nullopt);
    m.onModificationCreated("B", "src", std::string("A"));
    m.editsFor("A").append(setNote(0, 10, 1));
    const SessionState saved = m.snapshot();
    m.editsFor("B").append(setNote(10, 20, 2)); // shared with A
    REQUIRE(m.editsFor("A").ops().size() == 2);

    m.restore(saved, identity, [](const std::string& id) { return id == "A"; });
    REQUIRE(m.sharedGroupId("A") == m.sharedGroupId("B"));
    REQUIRE(m.editsFor("B").ops().size() == 2); // B's edits are not rolled back
    REQUIRE(m.editsFor("A").ops().size() == 2); // and A shares them
}

TEST_CASE("docmodel_reload_keeps_clone_edits_whatever_the_id_order")
{
    // On reload the host creates every modification on its own (each with an empty group) and then
    // restores. The clone "A" sorts before the original "B", whose id names the shared group.
    DocumentModel m;
    m.onModificationCreated("B", "src", std::nullopt);
    m.onModificationCreated("A", "src", std::string("B"));
    m.onModificationCreated("C", "src", std::string("B"));
    m.editsFor("B").append(setNote(0, 10, 5));
    const SessionState saved = m.snapshot();

    DocumentModel n;
    for (const char* id : {"A", "B", "C"})
        n.onModificationCreated(id, "src", std::nullopt);
    n.restore(saved, identity, [](const std::string&) { return true; });
    for (const char* id : {"A", "B", "C"})
    {
        REQUIRE(n.editsFor(id).ops().size() == 1);
        REQUIRE(n.sharedGroupId(id) == n.sharedGroupId("B"));
    }
}

TEST_CASE("docmodel_reload_one_modification_per_restore_keeps_clone_edits")
{
    DocumentModel m;
    m.onModificationCreated("B", "src", std::nullopt);
    m.onModificationCreated("A", "src", std::string("B"));
    m.editsFor("B").append(setNote(0, 10, 5));
    const SessionState saved = m.snapshot();

    DocumentModel n;
    n.onModificationCreated("A", "src", std::nullopt);
    n.onModificationCreated("B", "src", std::nullopt);
    n.restore(saved, identity, [](const std::string& id) { return id == "A"; });
    n.restore(saved, identity, [](const std::string& id) { return id == "B"; });
    REQUIRE(n.editsFor("A").ops().size() == 1);
    REQUIRE(n.editsFor("B").ops().size() == 1);
    REQUIRE(n.sharedGroupId("A") == n.sharedGroupId("B"));
}

TEST_CASE("docmodel_partial_restore_group_id_collision")
{
    // Two documents that both used the group id "grp-X" for unrelated groups.
    DocumentModel src;
    src.onModificationCreated("X", "s1", std::nullopt);
    src.editsFor("X").append(setNote(0, 10, 1));
    const SessionState saved = src.snapshot();

    DocumentModel m;
    m.onModificationCreated("X", "s2", std::nullopt); // live group "grp-X"
    m.editsFor("X").append(setNote(5, 6, 9));
    m.editsFor("X").append(setNote(6, 7, 9));
    REQUIRE(m.sharedGroupId("X") == saved.modifications[0].sharedGroupId);
    // Restore a different id carrying the colliding group id.
    m.restore(saved, [](const std::string& id) { return id + "2"; }, [](const std::string&) { return true; });
    REQUIRE(m.editsFor("X").ops().size() == 2);  // live group untouched
    REQUIRE(m.editsFor("X2").ops().size() == 1); // restored edits
    REQUIRE(m.sharedGroupId("X2") != m.sharedGroupId("X"));
}
