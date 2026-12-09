#pragma once

#include <hvda/model/Edit.h>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>

// Document model at modification level. Framework-free; the ARA document controller is a thin adapter
// over it. Not used on the audio thread and not synchronised: the adapter serialises access.
// Region churn is invisible to this model by design: edits hang off modifications, so destroying and
// recreating regions never touches them.

namespace hvda
{
struct SessionState;

/// Maps a persistent id stored in a SessionState to the id the host uses now.
using IdRemap = std::function<std::string(const std::string&)>;

/// Separate remaps for the two persistent-id namespaces (a source and a modification may share an id).
struct IdRemaps
{
    IdRemap modification;
    IdRemap source;
    /// Restoring into a group that has live, edited members normally keeps the live edits; true makes the
    /// restored edits replace them (accepting a recovery copy).
    bool replaceLiveEdits = false;
};

struct ModificationState
{
    std::string modPersistentId, sourcePersistentId, sharedGroupId;
    /// Within a DocumentModel the live edits belong to the shared group (see DocumentModel::editsFor);
    /// in a snapshot every member of a group carries a copy of the group's list.
    EditList edits;
};

class DocumentModel
{
public:
    /// Registers a modification. If `cloneOf` names a known modification, the new one joins its shared
    /// group ("take edits": all members see the same EditList); otherwise it gets a fresh group.
    /// Idempotent: announcing an already-known id changes nothing.
    void onModificationCreated(const std::string& id, const std::string& sourceId, const std::optional<std::string>& cloneOf);
    /// Forgets the modification; its group lives on while other members remain. Unknown ids are ignored.
    void onModificationDestroyed(const std::string& id);

    bool contains(const std::string& id) const { return mods_.count(id) != 0; }
    /// The three accessors below throw std::out_of_range for an unknown id.
    EditList& editsFor(const std::string& id);
    const std::string& sharedGroupId(const std::string& id) const;
    const std::string& sourceId(const std::string& id) const;

    /// The host changed a modification's persistent id: the modification keeps its group and edits.
    /// False (nothing changed) if `from` is unknown or `to` is already taken.
    bool renameModification(const std::string& from, const std::string& to);
    /// The host changed a source's persistent id: every modification of it follows.
    void renameSource(const std::string& from, const std::string& to);
    /// Raises revision() to at least `r` (never lowers it).
    void advanceRevisionTo(uint64_t r);

    /// Moves the modification into a fresh group holding a copy of its current edits.
    void makeUnique(const std::string& id);

    /// Monotonic across edits, structural changes and restore (a restore makes it equal the snapshot's).
    uint64_t revision() const;

    SessionState snapshot() const;
    /// Replaces the whole document with `state`; every persistent id goes through `remap`.
    void restore(const SessionState& state, const IdRemap& remap);
    /// Partial restore, for a host that restores only some regions: only modifications whose id in
    /// `state` (before remapping) satisfies `filter` are applied; they replace the same (remapped) id if
    /// present and are added otherwise. All other modifications are left as they are, and so are their edits:
    /// if the restored modification's group still has live members that were in the same group in `state`,
    /// it rejoins that live group and the live edits win (take edits stay shared; nothing is rolled back
    /// for the others). If the group id is live but unrelated, the restored modification gets a fresh
    /// group holding the restored edits.
    void restore(const SessionState& state, const IdRemap& remap, const std::function<bool(const std::string&)>& filter);
    /// As above, with separate modification / source remaps (null members: identity).
    void restore(const SessionState& state, const IdRemaps& remaps, const std::function<bool(const std::string&)>& filter);

    static constexpr uint32_t kSchemaVersion = 1;

private:
    struct Mod
    {
        std::string sourceId, groupId;
    };
    void detach(const std::string& id);
    std::string freshGroupId(const std::string& id) const;

    std::map<std::string, Mod> mods_;
    std::map<std::string, EditList> groups_;
    uint64_t structRev_ = 0;
};
} // namespace hvda
