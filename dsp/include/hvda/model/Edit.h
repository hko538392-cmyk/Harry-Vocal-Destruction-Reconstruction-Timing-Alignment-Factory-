#pragma once

#include <hvda/analysis/CrudeNotes.h>
#include <hvda/model/SampleRange.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// Edit model. Framework-free. Not used on the audio thread; nothing here is synchronised, so callers
// (the ARA adapter) must serialise access themselves. All positions are source samples (int64) only:
// no musical-time fields, and note identity is a sample range, never an analysis-generated id.

namespace hvda
{
/// The edit on one note. Identity is `anchor`.
struct NoteEdit
{
    SampleRange anchor;
    float pitchCents = 0, drift = 1, modulation = 1, formantSemis = 0, gainDb = 0;
    int64_t timeOffset = 0;

    friend bool operator==(const NoteEdit& a, const NoteEdit& b)
    {
        return a.anchor == b.anchor && a.pitchCents == b.pitchCents && a.drift == b.drift
            && a.modulation == b.modulation && a.formantSemis == b.formantSemis && a.gainDb == b.gainDb
            && a.timeOffset == b.timeOffset;
    }
};

enum class OpType : uint8_t
{
    SetNote,
    SplitNote,
    MergeNotes,
    SetTransition,
    AlignOffset ///< reserved for M3 dub offsets
};

/// One entry of an EditList. `seq` is assigned by EditList::append.
/// Payload schema is per OpType and versioned: byte 0 is the payload version for that OpType.
/// Only SetNote has a defined encoding (version 1, see encodeSetNote); the other OpTypes are reserved:
/// their payload is opaque to this layer and must also start with its own version byte.
struct EditOp
{
    uint64_t seq = 0;
    OpType type = OpType::SetNote;
    SampleRange range;
    std::vector<uint8_t> payload;
};

constexpr uint8_t kSetNotePayloadVersion = 1;
constexpr std::size_t kSetNotePayloadSize = 1 + 8 + 8 + 5 * 4 + 8;

/// SetNote payload v1, little-endian: u8 version | i64 anchor.start | i64 anchor.end | f32 pitchCents |
/// f32 drift | f32 modulation | f32 formantSemis | f32 gainDb | i64 timeOffset (floats as IEEE-754 bits).
std::vector<uint8_t> encodeSetNote(const NoteEdit& edit);
/// nullopt if the size or version is not recognised.
std::optional<NoteEdit> decodeSetNote(const std::vector<uint8_t>& payload);

/// Linear undo/redo history. Not thread-safe.
class EditList
{
public:
    /// Appends `op` (its `seq` is overwritten with a fresh, never-reused, strictly increasing value),
    /// clears the redo stack and bumps revision(). Returns the assigned seq.
    uint64_t append(EditOp op);
    /// Moves the last op to the redo stack. False if there is nothing to undo.
    bool undo();
    /// Re-applies the most recently undone op (keeping its original seq). False if nothing to redo.
    bool redo();
    /// The active (not undone) ops, oldest first.
    const std::vector<EditOp>& ops() const { return ops_; }
    /// Bumped by every successful append/undo/redo.
    uint64_t revision() const { return revision_; }
    /// The undone ops, in undo order (the next redo() re-applies the LAST element).
    const std::vector<EditOp>& redoOps() const { return redo_; }
    /// The highest seq ever assigned (never decreases, even across undo).
    uint64_t lastSeq() const { return lastSeq_; }
    /// Rebuilds a list from persisted parts (used by the state codec). No validation beyond keeping
    /// lastSeq at least as large as every seq present, so later appends can never reuse a seq.
    static EditList fromParts(std::vector<EditOp> ops, std::vector<EditOp> redo, uint64_t lastSeq, uint64_t revision);
    /// Active ops with seq > `seq`, oldest first (pass the last seq you have seen; 0 for everything).
    std::vector<EditOp> diffSince(uint64_t seq) const;

private:
    std::vector<EditOp> ops_;
    std::vector<EditOp> redo_;
    uint64_t lastSeq_ = 0;
    uint64_t revision_ = 0;
};

/// A NoteEdit plus whether it is currently bound to a note of the latest analysis.
struct BoundNoteEdit
{
    NoteEdit edit;
    bool bound = true;
    uint64_t seq = 0; ///< recency of the edit (op seq when replayed from an EditList); the higher one wins a rebind conflict
};

/// The set of per-note edits, one per anchor. Edits are never dropped by rebind(); those that find no
/// note are kept with their old anchor and flagged `bound == false`.
class NoteEditStore
{
public:
    /// Replays the SetNote ops of `list` in order (later ops on the same anchor replace earlier ones).
    /// Ops with an unrecognised payload are skipped.
    static NoteEditStore fromEditList(const EditList& list);

    /// Inserts, or replaces the edit with an equal anchor. The result is bound. `seq` is its recency
    /// (0 = newer than everything set so far).
    void set(const NoteEdit& edit, uint64_t seq = 0);
    const std::vector<BoundNoteEdit>& edits() const { return edits_; }
    std::size_t unboundCount() const;

    /// Re-binds every edit after re-analysis. An edit binds to the note whose range overlaps its anchor by
    /// at least 50% of the anchor's length (the note with the largest overlap if several qualify, the
    /// earliest on a tie); its anchor becomes that note's range. Otherwise it keeps its anchor and is
    /// flagged unbound (and may bind again on a later rebind). Edits with an empty anchor never bind.
    /// If several edits would bind to the same note, only the most recent (highest seq) binds; the others
    /// are kept and flagged unbound, so anchors stay unique.
    void rebind(const std::vector<CrudeNote>& notes);

private:
    std::vector<BoundNoteEdit> edits_;
    uint64_t lastSeq_ = 0;
};
} // namespace hvda
