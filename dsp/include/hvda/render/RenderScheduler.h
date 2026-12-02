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
    RenderScheduler(RenderCache& cache, int workers, RenderFn fn);
    ~RenderScheduler(); ///< cancelAll(), then joins the workers (waits only for renders already running)
    RenderScheduler(const RenderScheduler&) = delete;
    RenderScheduler& operator=(const RenderScheduler&) = delete;

    void invalidate(RenderRegion region);
    void setPriorityWindow(int64_t start, int64_t end);
    /// Blocks until no current render overlaps [s, e), then returns true unless a render that overlaps it
    /// FAILED (RenderFn threw, or its output was rejected / could not be published): that returns false
    /// at once. A failed span stays marked until a later invalidate or cancelAll covers it; the cache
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

    void workerLoop();
    std::shared_ptr<Job> pickLocked();
    bool hasQueuedLocked() const;
    std::shared_ptr<Job> makeJobLocked(const RenderRegion& r);
    void dropStaleLocked(const std::shared_ptr<Job>& j) noexcept;
    void clearFailedLocked(int64_t a, int64_t b);
    bool failedOverlapsLocked(int64_t a, int64_t b) const;

    RenderCache& cache_;
    RenderFn fn_;
    std::mutex mu_;
    std::condition_variable workCv_, doneCv_;
    std::vector<std::shared_ptr<Job>> jobs_; ///< queued + running (running may be stale)
    int64_t winStart_ = 0, winEnd_ = 0;
    uint64_t seq_ = 0;
    std::vector<Span> failedSpans_;
    std::atomic<uint64_t> failed_{0};
    bool stop_ = false;
    std::vector<std::thread> threads_;
};
} // namespace hvda
