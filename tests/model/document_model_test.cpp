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

TEST_CASE("docmodel_recomp_keeps_edits")
{
    DocumentModel m;
    m.onModificationCreated("A", "src", std::nullopt);
    m.editsFor("A").append(setNote(0, 10, 5));
    // Regions are not modelled: destroying and recreating them over the modification never reaches the
    // model. A host re-announcing the modification must not reset it either.
    m.onModificationCreated("A", "src", std::nullopt);
    REQUIRE(m.editsFor("A").ops().size() == 1);

    // A group survives the destruction of one member, and a destroyed clone does not take edits away.
    m.onModificationCreated("B", "src", std::string("A"));
    m.onModificationDestroyed("A");
    REQUIRE_FALSE(m.contains("A"));
    REQUIRE(m.editsFor("B").ops().size() == 1);
    m.onModificationDestroyed("nonexistent");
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
