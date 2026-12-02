#include <hvda/model/Edit.h>

#include <catch2/catch_test_macros.hpp>

using namespace hvda;

namespace
{
EditOp op(int64_t a, int64_t b)
{
    NoteEdit e;
    e.anchor = {a, b};
    e.pitchCents = static_cast<float>(a);
    return {0, OpType::SetNote, e.anchor, encodeSetNote(e)};
}
} // namespace

TEST_CASE("editlist_undo_redo")
{
    EditList l;
    REQUIRE_FALSE(l.undo());
    REQUIRE_FALSE(l.redo());
    const uint64_t s1 = l.append(op(0, 10));
    const uint64_t s2 = l.append(op(10, 20));
    REQUIRE(s2 > s1);
    REQUIRE(l.ops().size() == 2);
    REQUIRE(l.undo());
    REQUIRE(l.ops().size() == 1);
    REQUIRE(l.ops()[0].seq == s1);
    REQUIRE(l.redo());
    REQUIRE(l.ops().size() == 2);
    REQUIRE(l.ops()[1].seq == s2); // redo keeps the original seq
    REQUIRE_FALSE(l.redo());
    REQUIRE(l.undo());
    REQUIRE(l.undo());
    REQUIRE(l.ops().empty());
    REQUIRE_FALSE(l.undo());
}

TEST_CASE("editlist_diff_since")
{
    EditList l;
    const uint64_t s1 = l.append(op(0, 10));
    const uint64_t s2 = l.append(op(10, 20));
    const uint64_t s3 = l.append(op(20, 30));
    REQUIRE(l.diffSince(0).size() == 3);
    auto d = l.diffSince(s1);
    REQUIRE(d.size() == 2);
    REQUIRE(d[0].seq == s2);
    REQUIRE(d[1].seq == s3);
    REQUIRE(l.diffSince(s3).empty());
    const uint64_t rev = l.revision();
    l.undo();
    REQUIRE(l.revision() > rev);
    REQUIRE(l.diffSince(s1).size() == 1); // an undone op is no longer part of the diff
}

TEST_CASE("editlist_redo_cleared_on_append")
{
    EditList l;
    l.append(op(0, 10));
    l.append(op(10, 20));
    REQUIRE(l.undo());
    const uint64_t s3 = l.append(op(30, 40));
    REQUIRE_FALSE(l.redo());
    REQUIRE(l.ops().size() == 2);
    REQUIRE(l.ops()[1].seq == s3);
    REQUIRE(s3 > 2); // seqs are never reused
}

TEST_CASE("setnote_payload_round_trips")
{
    NoteEdit e;
    e.anchor = {-5, 9'000'000'000LL};
    e.pitchCents = -37.5f;
    e.drift = 0.25f;
    e.modulation = 1.5f;
    e.formantSemis = -2.0f;
    e.gainDb = 3.25f;
    e.timeOffset = -1234567890123LL;
    const auto bytes = encodeSetNote(e);
    REQUIRE(bytes.size() == kSetNotePayloadSize);
    REQUIRE(bytes[0] == kSetNotePayloadVersion);
    REQUIRE(bytes[1] == 0xFB); // anchor.start = -5, little-endian
    const auto back = decodeSetNote(bytes);
    REQUIRE(back.has_value());
    REQUIRE(*back == e);

    auto bad = bytes;
    bad[0] = 99;
    REQUIRE_FALSE(decodeSetNote(bad).has_value());
    bad = bytes;
    bad.pop_back();
    REQUIRE_FALSE(decodeSetNote(bad).has_value());
    REQUIRE_FALSE(decodeSetNote({}).has_value());
    bad = bytes;
    bad.push_back(0);
    REQUIRE_FALSE(decodeSetNote(bad).has_value());
    bad = bytes;
    bad[0] = 0;
    REQUIRE_FALSE(decodeSetNote(bad).has_value());
}

TEST_CASE("edit_rebinds_after_reanalysis")
{
    // 30 ms at 48 kHz = 1440 samples.
    EditList l;
    NoteEdit e;
    e.anchor = {48000, 96000};
    e.pitchCents = 40.0f;
    e.gainDb = -2.0f;
    EditOp o{0, OpType::SetNote, e.anchor, encodeSetNote(e)};
    l.append(o);
    NoteEditStore store = NoteEditStore::fromEditList(l);
    REQUIRE(store.edits().size() == 1);

    std::vector<CrudeNote> notes = {{{0, 49440}, 0.0f}, {{49440, 97440}, 200.0f}, {{97440, 150000}, 0.0f}};
    store.rebind(notes);
    REQUIRE(store.edits().size() == 1);
    REQUIRE(store.edits()[0].bound);
    REQUIRE(store.edits()[0].edit.anchor == SampleRange{49440, 97440});
    REQUIRE(store.edits()[0].edit.pitchCents == 40.0f);
    REQUIRE(store.edits()[0].edit.gainDb == -2.0f);
    REQUIRE(store.unboundCount() == 0);
}

TEST_CASE("edit_rebind_picks_largest_overlap_and_boundary")
{
    NoteEdit e;
    e.anchor = {0, 100};
    auto rebound = [&](const std::vector<CrudeNote>& notes) {
        NoteEditStore s;
        s.set(e);
        s.rebind(notes);
        return s.edits()[0];
    };
    // Exactly 50% overlap binds.
    REQUIRE(rebound({{{50, 150}, 0.0f}}).bound);
    // The larger overlap wins.
    REQUIRE(rebound({{{40, 140}, 0.0f}, {{0, 70}, 0.0f}}).edit.anchor == SampleRange{0, 70});
    // 49 samples of 100 does not bind.
    REQUIRE_FALSE(rebound({{{51, 151}, 0.0f}}).bound);
    // Two candidates each under 50%: unbound.
    REQUIRE_FALSE(rebound({{{0, 40}, 0.0f}, {{60, 100}, 0.0f}}).bound);
    // An exact 50/50 tie goes to the earlier note.
    REQUIRE(rebound({{{0, 50}, 0.0f}, {{50, 100}, 0.0f}}).edit.anchor == SampleRange{0, 50});
    // A split note binds to the larger fragment and the anchor is rewritten.
    const auto split = rebound({{{0, 30}, 0.0f}, {{30, 100}, 0.0f}});
    REQUIRE(split.bound);
    REQUIRE(split.edit.anchor == SampleRange{30, 100});
}

TEST_CASE("edit_rebind_conflict_most_recent_wins")
{
    NoteEditStore s;
    NoteEdit older, newer;
    older.anchor = {0, 100};
    older.pitchCents = 1;
    newer.anchor = {10, 110};
    newer.pitchCents = 2;
    s.set(older);
    s.set(newer);
    s.rebind({{{0, 120}, 0.0f}});
    REQUIRE(s.edits().size() == 2);
    REQUIRE_FALSE(s.edits()[0].bound);
    REQUIRE(s.edits()[0].edit.anchor == older.anchor);
    REQUIRE(s.edits()[1].bound);
    REQUIRE(s.edits()[1].edit.anchor == SampleRange{0, 120});
    REQUIRE(s.unboundCount() == 1);

    // Recency is the op seq, not position: re-setting the first edit makes it the winner.
    NoteEditStore t;
    t.set(older);
    t.set(newer);
    t.set(older);
    t.rebind({{{0, 120}, 0.0f}});
    REQUIRE(t.edits()[0].bound);
    REQUIRE_FALSE(t.edits()[1].bound);
}

TEST_CASE("edit_unbound_kept_flagged")
{
    NoteEditStore s;
    NoteEdit a, b;
    a.anchor = {0, 1000};
    a.pitchCents = 10.0f;
    b.anchor = {5000, 6000};
    b.pitchCents = 20.0f;
    s.set(a);
    s.set(b);
    s.rebind({{{0, 1000}, 0.0f}}); // nothing near b
    REQUIRE(s.edits().size() == 2);
    REQUIRE(s.edits()[0].bound);
    REQUIRE_FALSE(s.edits()[1].bound);
    REQUIRE(s.edits()[1].edit.anchor == b.anchor); // old anchor retained
    REQUIRE(s.edits()[1].edit.pitchCents == 20.0f);
    REQUIRE(s.unboundCount() == 1);
    // A later analysis that has a matching note binds it again.
    s.rebind({{{0, 1000}, 0.0f}, {{4900, 6100}, 0.0f}});
    REQUIRE(s.unboundCount() == 0);
    REQUIRE(s.edits()[1].edit.anchor == SampleRange{4900, 6100});
}
