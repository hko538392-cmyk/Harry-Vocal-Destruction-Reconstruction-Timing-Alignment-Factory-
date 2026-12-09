#include <hvda/model/DocumentModel.h>
#include <hvda/model/SessionState.h>

namespace hvda
{
std::string DocumentModel::freshGroupId(const std::string& id) const
{
    std::string g = "grp-" + id;
    for (int n = 2; groups_.count(g) != 0; ++n)
        g = "grp-" + id + "#" + std::to_string(n);
    return g;
}

void DocumentModel::onModificationCreated(const std::string& id, const std::string& sourceId, const std::optional<std::string>& cloneOf)
{
    if (mods_.count(id) != 0)
        return;
    std::string group;
    if (cloneOf)
    {
        auto it = mods_.find(*cloneOf);
        if (it != mods_.end())
            group = it->second.groupId;
    }
    if (group.empty())
    {
        group = freshGroupId(id);
        groups_[group];
    }
    mods_[id] = {sourceId, group};
    ++structRev_;
}

void DocumentModel::detach(const std::string& id)
{
    auto it = mods_.find(id);
    if (it == mods_.end())
        return;
    const std::string group = it->second.groupId;
    mods_.erase(it);
    for (const auto& m : mods_)
        if (m.second.groupId == group)
            return;
    auto g = groups_.find(group);
    structRev_ += g->second.revision(); // keep revision() monotonic when a group's own count vanishes
    groups_.erase(g);
}

void DocumentModel::onModificationDestroyed(const std::string& id)
{
    if (mods_.count(id) == 0)
        return;
    detach(id);
    ++structRev_;
}

EditList& DocumentModel::editsFor(const std::string& id) { return groups_.at(mods_.at(id).groupId); }
const std::string& DocumentModel::sharedGroupId(const std::string& id) const { return mods_.at(id).groupId; }
const std::string& DocumentModel::sourceId(const std::string& id) const { return mods_.at(id).sourceId; }

bool DocumentModel::renameModification(const std::string& from, const std::string& to)
{
    if (from == to)
        return mods_.count(from) != 0;
    auto it = mods_.find(from);
    if (it == mods_.end() || mods_.count(to) != 0)
        return false;
    Mod m = it->second;
    mods_.erase(it);
    mods_[to] = std::move(m);
    ++structRev_;
    return true;
}

void DocumentModel::renameSource(const std::string& from, const std::string& to)
{
    bool any = false;
    for (auto& m : mods_)
        if (m.second.sourceId == from)
        {
            m.second.sourceId = to;
            any = true;
        }
    if (any)
        ++structRev_;
}

void DocumentModel::advanceRevisionTo(uint64_t r)
{
    const uint64_t cur = revision();
    if (r > cur)
        structRev_ += r - cur;
}

void DocumentModel::makeUnique(const std::string& id)
{
    Mod& m = mods_.at(id);
    EditList copy = groups_.at(m.groupId);
    int members = 0;
    for (const auto& o : mods_)
        members += o.second.groupId == m.groupId;
    if (members == 1)
        return; // already alone in its group
    const std::string g = freshGroupId(id);
    groups_[g] = std::move(copy);
    m.groupId = g;
    ++structRev_;
}

uint64_t DocumentModel::revision() const
{
    uint64_t r = structRev_;
    for (const auto& g : groups_)
        r += g.second.revision();
    return r;
}

SessionState DocumentModel::snapshot() const
{
    SessionState s;
    s.schemaVersion = kSchemaVersion;
    s.revision = revision();
    for (const auto& m : mods_)
        s.modifications.push_back({m.first, m.second.sourceId, m.second.groupId, groups_.at(m.second.groupId)});
    return s;
}

void DocumentModel::restore(const SessionState& state, const IdRemap& remap)
{
    mods_.clear();
    groups_.clear();
    structRev_ = 0;
    restore(state, remap, [](const std::string&) { return true; });
    uint64_t sum = 0;
    for (const auto& g : groups_)
        sum += g.second.revision();
    structRev_ = state.revision > sum ? state.revision - sum : 0;
}

void DocumentModel::restore(const SessionState& state, const IdRemap& remap, const std::function<bool(const std::string&)>& filter)
{
    restore(state, IdRemaps{remap, remap}, filter);
}

void DocumentModel::restore(const SessionState& state, const IdRemaps& remaps, const std::function<bool(const std::string&)>& filter)
{
    const auto modId = [&](const std::string& id) { return remaps.modification ? remaps.modification(id) : id; };
    const auto srcId = [&](const std::string& id) { return remaps.source ? remaps.source(id) : id; };
    for (const auto& ms : state.modifications)
    {
        if (!filter(ms.modPersistentId))
            continue;
        const std::string id = modId(ms.modPersistentId);
        const std::string src = srcId(ms.sourcePersistentId);
        detach(id);
        std::string group = ms.sharedGroupId.empty() ? freshGroupId(id) : ms.sharedGroupId;
        auto live = groups_.find(group);
        if (live != groups_.end())
        {
            // The group id is live. It is the same group if one of its members is also a member of the
            // state's group (live edits win, so take edits stay shared); otherwise it is an unrelated
            // group that happens to share the id, and the restored mod gets a fresh group instead.
            bool related = false;
            for (const auto& other : state.modifications)
            {
                if (other.sharedGroupId != ms.sharedGroupId)
                    continue;
                auto m = mods_.find(modId(other.modPersistentId));
                related = related || (m != mods_.end() && m->second.groupId == group);
            }
            if (!related)
            {
                group = freshGroupId(id);
                groups_[group] = ms.edits;
            }
            else if (live->second.revision() == 0 || remaps.replaceLiveEdits)
                // Never edited: the empty group a member got when the host created it for this load, so
                // there are no live edits to keep. It takes the state's (as it does when told to replace).
                live->second = ms.edits;
        }
        else
            groups_[group] = ms.edits;
        mods_[id] = {src, group};
        ++structRev_;
    }
}
} // namespace hvda
