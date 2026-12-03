#pragma once

#include <hvda/plugin/ControllerCore.h>

#include <set>
#include <string>
#include <vector>

namespace hvda::plugin
{
/// The mute / solo state ONE editor has set. Solo is scoped to the modifications this editor shows, so it
/// never silences another editor's tracks, and everything it set is cleared when the editor closes
/// (transient, like A/B; never persisted). Message thread only.
class MixSession
{
public:
    explicit MixSession(ControllerCore& core) : core_(core), id_(core.openMixSession()) {}
    ~MixSession() { core_.closeMixSession(id_, std::vector<std::string>(touched_.begin(), touched_.end())); }
    MixSession(const MixSession&) = delete;
    MixSession& operator=(const MixSession&) = delete;

    /// The modifications this editor currently shows. Silencing is recomputed, so a track that left the scope
    /// is released unless another editor's solo still silences it.
    void setScope(std::vector<std::string> ids)
    {
        if (ids == scope_)
            return;
        scope_ = std::move(ids);
        core_.setMixScope(id_, scope_);
    }
    void setMuted(const std::string& id, bool on)
    {
        touched_.insert(id);
        core_.setTrackMute(id, on);
    }
    void setSoloed(const std::string& id, bool on)
    {
        touched_.insert(id);
        core_.setTrackSolo(id, on);
    }

private:
    ControllerCore& core_;
    uint64_t id_;
    std::vector<std::string> scope_;
    std::set<std::string> touched_;
};
} // namespace hvda::plugin
