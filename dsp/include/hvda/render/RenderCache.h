#pragma once

#include <hvda/io/Wav.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace hvda
{
/// A span of one modification's timeline that needs (re-)rendering. `upstreamRev` is the guide
/// revision (M3 live-linking); `editRev` the edit revision. A render of (editRev, upstreamRev) never
/// overwrites audio published for a lexicographically newer pair.
struct RenderRegion
{
    std::string modId;
    int64_t start = 0; ///< [start, end) in timeline samples
    int64_t end = 0;
    uint64_t editRev = 0;
    uint64_t upstreamRev = 0;
};

/// Rendered audio for one modification, read by the audio thread and written by render workers.
///
/// Serves the LAST GOOD render: a region being re-rendered keeps playing its previous render, and the
/// original audio is served only where no render ever existed. Positions are samples of the
/// modification's timeline [0, length()); outside it read() yields silence.
///
/// Publication. All state the audio thread needs lives in one immutable Snapshot (sorted, disjoint
/// pieces of rendered audio + the pending list). Writers (serialised by a mutex, never the audio
/// thread) build a modified copy and publish it with one seq_cst atomic pointer store; pieces share
/// immutable payload buffers, so a publish copies only the piece table, never audio.
///
/// Reclamation. read() / isPending() / renderedRev() bracket their pointer use with an atomic reader
/// count (two RMWs; no locks, no allocation, no loops). A replaced Snapshot is parked on a retired
/// list and freed (by a writer thread, in reclaim()) only after a moment at which the reader count was
/// observed to be zero AFTER the swap: any reader that could hold the old pointer incremented the count
/// before the swap (seq_cst total order), so a later zero means it has finished. The audio thread
/// therefore never frees, and a reader can never see freed memory.
class RenderCache
{
public:
    /// `original` is the unprocessed audio of the modification (copied; immutable afterwards).
    explicit RenderCache(AudioBuffer original);
    /// Shares an immutable original (no copy), so several modifications of one source can share one
    /// buffer. Must not be null. The cache's timeline is the original's sample timeline: positions map
    /// 1:1 to source samples (identity TimeMap; the M1 renders never move time).
    explicit RenderCache(std::shared_ptr<const AudioBuffer> original);
    ~RenderCache();
    RenderCache(const RenderCache&) = delete;
    RenderCache& operator=(const RenderCache&) = delete;

    // ---- audio thread (wait-free apart from a bounded pair of atomic RMWs) ----

    /// Copies `n` samples starting at timeline position `modificationPos` into out[0..ch). Channels the
    /// cache does not have are zeroed; positions outside [0, length()) are zero.
    void read(int64_t modificationPos, float* const* out, int ch, int n) const noexcept;
    /// True when any queued or running render overlaps [s, e).
    bool isPending(int64_t s, int64_t e) const noexcept;
    /// Smallest editRev among the renders covering [s, e); 0 when any part of it was never rendered
    /// (or the range is empty).
    uint64_t renderedRev(int64_t s, int64_t e) const noexcept;

    // ---- writers (message thread / render workers; never the audio thread) ----

    int64_t length() const noexcept { return length_; }
    int channels() const noexcept { return channels_; }
    double sampleRate() const noexcept { return sampleRate_; }

    /// Marks [s, e) pending; returns an id for endPending().
    uint64_t beginPending(int64_t s, int64_t e);
    void endPending(uint64_t id);
    /// Outcome of a publish. Superseded: the buffer was valid but every sample of the region is already
    /// owned by a lexicographically newer render, so nothing changed (not a failure: the newer audio
    /// is what should play). Rejected: the buffer does not match the region / cache.
    enum class PublishResult
    {
        Published,
        Superseded,
        Rejected
    };
    /// Publishes `rendered` (channels x (end - start) samples) for the region. Parts of the region
    /// already covered by a lexicographically newer (editRev, upstreamRev) render are left alone.
    PublishResult publishResult(const RenderRegion& region, AudioBuffer&& rendered);
    /// Same as publishResult() == Published (kept for existing callers): false both when rejected and
    /// when fully superseded. The scheduler uses publishResult() and treats Superseded as success.
    bool publish(const RenderRegion& region, AudioBuffer&& rendered)
    {
        return publishResult(region, std::move(rendered)) == PublishResult::Published;
    }
    /// Frees retired snapshots no reader can still hold (no-op while a read is in flight).
    void reclaim();
    /// Number of retired-but-not-yet-freed snapshots (diagnostics / tests).
    size_t retiredCount() const;

private:
    struct Payload
    {
        int64_t start = 0;
        std::vector<std::vector<float>> data;
    };
    struct Piece
    {
        int64_t start = 0, end = 0;
        uint64_t editRev = 0, upstreamRev = 0;
        std::shared_ptr<const Payload> payload;
    };
    struct Pending
    {
        uint64_t id = 0;
        int64_t start = 0, end = 0;
    };
    struct Snapshot
    {
        std::vector<Piece> pieces; ///< sorted by start, disjoint
        std::vector<Pending> pending;
    };
    struct ReadGuard;

    void swapIn(std::unique_ptr<const Snapshot> next); ///< caller holds mu_

    const std::shared_ptr<const AudioBuffer> original_;
    const int64_t length_;
    const int channels_;
    const double sampleRate_;

    mutable std::atomic<int> active_{0};
    std::atomic<const Snapshot*> current_{nullptr};
    mutable std::mutex mu_; ///< serialises writers
    std::vector<std::unique_ptr<const Snapshot>> retired_;
    uint64_t nextPendingId_ = 1;
};
} // namespace hvda
