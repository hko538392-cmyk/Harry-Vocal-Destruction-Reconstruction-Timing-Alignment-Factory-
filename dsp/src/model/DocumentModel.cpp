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
    for (const auto& ms : state.modifications)
    {
        if (!filter(ms.modPersistentId))
            continue;
        const std::string id = remap ? remap(ms.modPersistentId) : ms.modPersistentId;
        const std::string src = remap ? remap(ms.sourcePersistentId) : ms.sourcePersistentId;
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
                auto m = mods_.find(remap ? remap(other.modPersistentId) : other.modPersistentId);
                related = related || (m != mods_.end() && m->second.groupId == group);
            }
            if (!related)
            {
                group = freshGroupId(id);
                groups_[group] = ms.edits;
            }
        }
        else
            groups_[group] = ms.edits;
        mods_[id] = {src, group};
        ++structRev_;
    }
}
} // namespace hvda
