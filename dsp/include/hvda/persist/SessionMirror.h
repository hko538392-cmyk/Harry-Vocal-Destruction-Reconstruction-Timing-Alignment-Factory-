#pragma once

#include <hvda/model/SessionState.h>
#include <hvda/persist/FileSystem.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Crash-durable mirror of the session on disk, so a host crash never loses the user's edits.
//
// Layout: <root>/<key-hex>/gen{0,1,2}.hvda (+ gen*.hvda.tmp while writing). Each file is a full
// StateCodec blob. A write replaces the generation holding the OLDEST revision (or an unreadable /
// missing one), so the two newest valid generations always survive a crash mid-write.
// Write order: write temp -> fsync(file) -> rename over the slot -> fsync(dir).
// recover() returns the valid (Ok/Migrated) generation with the highest revision, so a corrupt newest
// file falls back to an older one.
//
// Threading model: NO timer thread. The owner calls noteChanged() on every edit and tick() regularly
// (the plugin calls it from its message thread). tick() writes when `debounce` has elapsed since the
// last noteChanged, or when the oldest unwritten change is older than 10 x debounce (so a continuous
// drag cannot starve the mirror). All members are serialised by an internal mutex. fsync can block, so
// tick() should not be called from the audio thread. Failures never propagate: the change stays
// pending and the next tick retries; failureCount() exposes them.

namespace hvda
{
class Clock
{
public:
    virtual ~Clock() = default;
    virtual std::chrono::steady_clock::time_point now() const = 0;
};

class SteadyClock : public Clock
{
public:
    std::chrono::steady_clock::time_point now() const override { return std::chrono::steady_clock::now(); }
};

/// Session key: two XXH64 values (different seeds) over the source ids sorted ascending, each followed
/// by its content hash. Independent of the host blob, so it is stable when that is missing.
std::array<uint8_t, 16> sessionKeyFor(const std::vector<std::pair<std::string, std::array<uint8_t, 32>>>& sourceHashes);
std::string sessionKeyHex(const std::array<uint8_t, 16>& key);
/// ~/Library/Application Support/HVDA/Sessions. Pure path computation: creates and touches nothing.
std::filesystem::path defaultSessionsRoot();

class SessionMirror
{
public:
    static constexpr int kGenerations = 3;

    /// `root` is the directory holding one subdirectory per session key (see defaultSessionsRoot()).
    /// Construction does no I/O.
    SessionMirror(std::filesystem::path root, FileSystem& fs, const Clock& clock,
                  std::chrono::milliseconds debounce = std::chrono::milliseconds(250));

    /// Records the latest state (keyed by state.sessionKey) and restarts the debounce window.
    void noteChanged(const SessionState& state);
    /// Writes the pending state now (no-op if nothing is pending).
    void flushNow();
    /// Writes the pending state if the debounce has elapsed. Call regularly from the owner's thread.
    void tick();

    std::optional<SessionState> recover(std::array<uint8_t, 16> sessionKey) const;
    std::optional<uint64_t> latestRevision(std::array<uint8_t, 16> sessionKey) const;

    bool hasPending() const;
    uint64_t failureCount() const;

private:
    using Slots = std::array<std::optional<uint64_t>, kGenerations>; ///< revision of each valid slot
    std::filesystem::path dirFor(const std::array<uint8_t, 16>& key) const;
    std::filesystem::path slotPath(const std::array<uint8_t, 16>& key, int slot) const;
    Slots scan(const std::array<uint8_t, 16>& key) const;
    bool writeLocked(); ///< true on success
    std::optional<SessionState> recoverLocked(const std::array<uint8_t, 16>& key, std::optional<uint64_t>* rev) const;

    std::filesystem::path root_;
    FileSystem& fs_;
    const Clock& clock_;
    std::chrono::milliseconds debounce_;
    mutable std::mutex mu_;
    std::optional<SessionState> pending_;
    std::chrono::steady_clock::time_point lastChange_{}, firstUnwritten_{};
    std::map<std::array<uint8_t, 16>, Slots> slotCache_;
    uint64_t failures_ = 0;
};
} // namespace hvda
