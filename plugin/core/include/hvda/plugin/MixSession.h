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
    explicit MixSession(ControllerCore& core) : core_(core) {}
    ~MixSession() { core_.clearTrackMix(std::vector<std::string>(touched_.begin(), touched_.end())); }
    MixSession(const MixSession&) = delete;
    MixSession& operator=(const MixSession&) = delete;

    /// The modifications this editor currently shows (re-applies solo silencing when it changed).
    void setScope(std::vector<std::string> ids)
    {
        if (ids == scope_)
            return;
        scope_ = std::move(ids);
        if (!touched_.empty())
            core_.refreshSoloScope(scope_);
    }
    void setMuted(const std::string& id, bool on)
    {
        touched_.insert(id);
        core_.setTrackMute(id, on);
    }
    void setSoloed(const std::string& id, bool on)
    {
        touched_.insert(id);
        core_.setTrackSolo(id, on, scope_);
    }

private:
    ControllerCore& core_;
    std::vector<std::string> scope_;
    std::set<std::string> touched_;
};
} // namespace hvda::plugin
