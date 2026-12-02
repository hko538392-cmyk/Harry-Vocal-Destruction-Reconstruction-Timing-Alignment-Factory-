#include <hvda/render/RenderScheduler.h>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace hvda
{
namespace
{
bool overlaps(int64_t a0, int64_t a1, int64_t b0, int64_t b1) { return a0 < b1 && b0 < a1; }
bool newerRev(const RenderRegion& a, const RenderRegion& b) // a strictly newer than b
{
    return a.editRev != b.editRev ? a.editRev > b.editRev : a.upstreamRev > b.upstreamRev;
}
} // namespace

RenderScheduler::RenderScheduler(RenderCache& cache, int workers, RenderFn fn) : cache_(cache), fn_(std::move(fn))
{
    const int n = std::max(1, workers);
    threads_.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        threads_.emplace_back([this] { workerLoop(); });
}

RenderScheduler::~RenderScheduler()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
        for (const auto& j : jobs_)
            dropStaleLocked(j);
    }
    workCv_.notify_all();
    doneCv_.notify_all();
    for (auto& t : threads_)
        t.join();
    cache_.reclaim();
}

std::shared_ptr<RenderScheduler::Job> RenderScheduler::makeJobLocked(const RenderRegion& r)
{
    auto j = std::make_shared<Job>();
    j->region = r;
    j->seq = seq_++;
    j->pendingId = cache_.beginPending(r.start, r.end);
    jobs_.push_back(j);
    return j;
}

/// Flags a job stale and ends its pending mark (idempotent). Queued jobs are removed by the caller.
void RenderScheduler::dropStaleLocked(const std::shared_ptr<Job>& j)
{
    if (j->stale)
        return;
    j->stale = true;
    cache_.endPending(j->pendingId);
}

void RenderScheduler::invalidate(RenderRegion region)
{
    region.start = std::max<int64_t>(region.start, 0);
    region.end = std::min<int64_t>(region.end, cache_.length());
    if (region.start >= region.end)
        return;

    std::lock_guard<std::mutex> lk(mu_);
    struct Range
    {
        int64_t a, b;
    };
    std::vector<Range> fresh{{region.start, region.end}}; // parts of the request that become jobs
    std::vector<RenderRegion> leftovers;                  // parts of superseded jobs outside the request
    std::vector<std::shared_ptr<Job>> superseded;

    for (const auto& j : jobs_)
    {
        if (j->stale || !overlaps(j->region.start, j->region.end, region.start, region.end))
            continue;
        if (newerRev(j->region, region))
        {
            // The existing job owns its span: cut it out of the request.
            std::vector<Range> rest;
            for (const Range& r : fresh)
            {
                if (!overlaps(r.a, r.b, j->region.start, j->region.end))
                {
                    rest.push_back(r);
                    continue;
                }
                if (j->region.start > r.a)
                    rest.push_back({r.a, j->region.start});
                if (j->region.end < r.b)
                    rest.push_back({j->region.end, r.b});
            }
            fresh.swap(rest);
        }
        else
        {
            superseded.push_back(j);
            RenderRegion l = j->region;
            if (l.start < region.start)
            {
                RenderRegion left = l;
                left.end = region.start;
                leftovers.push_back(left);
            }
            if (l.end > region.end)
            {
                RenderRegion right = l;
                right.start = region.end;
                leftovers.push_back(right);
            }
        }
    }

    // New pending marks first, then the old ones end: the span never reads as idle in between.
    for (const Range& r : fresh)
    {
        RenderRegion nr = region;
        nr.start = r.a;
        nr.end = r.b;
        makeJobLocked(nr);
    }
    for (const RenderRegion& l : leftovers)
        makeJobLocked(l);
    for (const auto& j : superseded)
    {
        dropStaleLocked(j);
        if (!j->running)
            jobs_.erase(std::remove(jobs_.begin(), jobs_.end(), j), jobs_.end());
    }
    workCv_.notify_all();
    doneCv_.notify_all();
}

void RenderScheduler::setPriorityWindow(int64_t start, int64_t end)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        winStart_ = start;
        winEnd_ = end;
    }
    workCv_.notify_all();
}

bool RenderScheduler::waitFor(int64_t s, int64_t e, std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lk(mu_);
    return doneCv_.wait_for(lk, timeout, [&] {
        return std::none_of(jobs_.begin(), jobs_.end(), [&](const std::shared_ptr<Job>& j) {
            return !j->stale && overlaps(j->region.start, j->region.end, s, e);
        });
    });
}

void RenderScheduler::cancelAll()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& j : jobs_)
            dropStaleLocked(j);
        jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), [](const std::shared_ptr<Job>& j) { return !j->running; }),
                    jobs_.end());
    }
    doneCv_.notify_all();
}

bool RenderScheduler::hasQueuedLocked() const
{
    return std::any_of(jobs_.begin(), jobs_.end(), [](const std::shared_ptr<Job>& j) { return !j->running && !j->stale; });
}

std::shared_ptr<RenderScheduler::Job> RenderScheduler::pickLocked()
{
    const bool haveWindow = winStart_ < winEnd_;
    std::shared_ptr<Job> best;
    // Key: priority class (0 = overlaps the window), then distance of the job's start from the window
    // start (class 0) or arrival order (class 1).
    int bestClass = 2;
    int64_t bestKey = 0;
    for (const auto& j : jobs_)
    {
        if (j->running || j->stale)
            continue;
        const bool prio = haveWindow && overlaps(j->region.start, j->region.end, winStart_, winEnd_);
        const int cls = prio ? 0 : 1;
        const int64_t key = prio ? std::llabs(j->region.start - winStart_) : static_cast<int64_t>(j->seq);
        if (!best || cls < bestClass || (cls == bestClass && key < bestKey))
        {
            best = j;
            bestClass = cls;
            bestKey = key;
        }
    }
    return best;
}

void RenderScheduler::workerLoop()
{
    std::unique_lock<std::mutex> lk(mu_);
    for (;;)
    {
        workCv_.wait(lk, [&] { return stop_ || hasQueuedLocked(); });
        if (stop_)
            return;
        std::shared_ptr<Job> job = pickLocked();
        if (!job)
            continue;
        job->running = true;
        const RenderRegion region = job->region;
        lk.unlock();

        AudioBuffer out;
        bool ok = false;
        try
        {
            fn_(region, out);
            ok = true;
        }
        catch (...)
        {
        }

        lk.lock();
        if (ok && !job->stale && !stop_)
            cache_.publish(region, std::move(out)); // under the lock: no invalidate can slip in between
        dropStaleLocked(job);                       // ends the pending mark if still current
        jobs_.erase(std::remove(jobs_.begin(), jobs_.end(), job), jobs_.end());
        doneCv_.notify_all();
        lk.unlock();
        out = AudioBuffer{};
        cache_.reclaim();
        lk.lock();
    }
}
} // namespace hvda
