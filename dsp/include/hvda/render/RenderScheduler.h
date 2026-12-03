#pragma once

#include <hvda/render/RenderCache.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace hvda
{
/// Renders the region's audio (channels x (end - start) samples) into `out`. Called on worker threads,
/// possibly concurrently for disjoint regions; must be a pure function of the document state it
/// captures. May throw: the region then keeps its last good render.
using RenderFn = std::function<void(const RenderRegion&, AudioBuffer& out)>;

class RenderScheduler;

/// A fixed set of render worker threads shared by any number of RenderSchedulers (one per
/// modification), so a document with N modifications runs `workers` threads, not workers x N.
/// Workers visit the registered schedulers round-robin and run one job at a time from whichever has
/// queued work (each scheduler still orders its own queue by its priority window).
/// The pool must outlive every scheduler attached to it.
class RenderPool
{
public:
    explicit RenderPool(int workers);
    ~RenderPool(); ///< stops and joins the workers; every scheduler must already be gone
    RenderPool(const RenderPool&) = delete;
    RenderPool& operator=(const RenderPool&) = delete;

    int workers() const noexcept { return static_cast<int>(threads_.size()); }
    /// Number of schedulers currently attached (diagnostics / tests).
    size_t attachedCount() const;

private:
    friend class RenderScheduler;
    struct Entry
    {
        RenderScheduler* sched = nullptr;
        int inFlight = 0;
        bool removing = false;
    };
    void attach(RenderScheduler* s);
    /// Detaches `s` and waits until no worker is inside it any more.
    void detach(RenderScheduler* s);
    /// New work may be available.
    void notify();
    void loop();

    mutable std::mutex mu_;
    std::condition_variable cv_, idleCv_;
    std::vector<std::unique_ptr<Entry>> entries_;
    uint64_t gen_ = 0;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

/// Background re-rendering into a RenderCache.
///
/// Queue. invalidate() makes `region` pending and queues it. Non-stale jobs are pairwise disjoint: an
/// older job overlapped by a newer invalidate is superseded (a running one is flagged stale and its
/// result discarded; the parts of it outside the new region are re-queued with their own revisions),
/// and an invalidate whose revisions are older than an overlapping job leaves that overlap to the job.
/// Priority. setPriorityWindow(s, e) makes the queued jobs overlapping the window run first, nearest
/// the window start first; everything else runs in arrival order.
/// Publication. A finished job is published under the scheduler lock only if it is still current (not
/// flagged stale), so a stale result is never published over a newer one; RenderCache::publish adds a
/// second revision check per sample range.
class RenderScheduler
{
public:
    /// Owns a private pool of `workers` threads.
    RenderScheduler(RenderCache& cache, int workers, RenderFn fn);
    /// Runs its jobs on a shared pool (which must outlive the scheduler).
    RenderScheduler(RenderCache& cache, RenderPool& pool, RenderFn fn);
    ~RenderScheduler(); ///< cancelAll(), then detaches from the pool (waits only for its renders already running)
    RenderScheduler(const RenderScheduler&) = delete;
    RenderScheduler& operator=(const RenderScheduler&) = delete;

    void invalidate(RenderRegion region);
    void setPriorityWindow(int64_t start, int64_t end);
    /// Blocks until no current render overlaps [s, e), then returns true unless a render that overlaps it
    /// FAILED (RenderFn threw, or its output was rejected / could not be published): that returns false.
    /// A render whose output was entirely superseded by a newer published render is NOT a failure
    /// (RenderCache::PublishResult::Superseded), so non-monotone invalidate revisions cannot make it
    /// fail spuriously. A failed span stays marked until a later invalidate or cancelAll covers it; the cache
    /// keeps its last good audio. Also false when the timeout expires first.
    bool waitFor(int64_t s, int64_t e, std::chrono::milliseconds timeout);
    /// Drops every queued job and discards the results of running ones; the cache keeps its last good
    /// audio and nothing is pending afterwards. Does not wait for running renders.
    void cancelAll();
    /// Number of render jobs that failed so far (no exception ever escapes a worker thread).
    uint64_t failedJobs() const noexcept { return failed_.load(); }

private:
    struct Span
    {
        int64_t a, b;
    };
    struct Job
    {
        RenderRegion region;
        uint64_t pendingId = 0;
        uint64_t seq = 0;
        bool running = false;
        bool stale = false;
    };

    friend class RenderPool;
    /// Runs one queued job on the calling (pool) thread; false when there was none.
    bool runOne();
    std::shared_ptr<Job> pickLocked();
    std::shared_ptr<Job> makeJobLocked(const RenderRegion& r);
    void dropStaleLocked(const std::shared_ptr<Job>& j) noexcept;
    void clearFailedLocked(int64_t a, int64_t b);
    bool failedOverlapsLocked(int64_t a, int64_t b) const;

    RenderCache& cache_;
    RenderFn fn_;
    std::unique_ptr<RenderPool> ownPool_; ///< set by the `workers` constructor only
    RenderPool* pool_ = nullptr;
    std::mutex mu_;
    std::condition_variable doneCv_;
    std::vector<std::shared_ptr<Job>> jobs_; ///< queued + running (running may be stale)
    int64_t winStart_ = 0, winEnd_ = 0;
    uint64_t seq_ = 0;
    std::vector<Span> failedSpans_;
    std::atomic<uint64_t> failed_{0};
    bool stop_ = false;
};
} // namespace hvda
