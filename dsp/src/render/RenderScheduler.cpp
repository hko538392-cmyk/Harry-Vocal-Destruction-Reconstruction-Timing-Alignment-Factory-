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

// ---------------------------------------------------------------------------------------------
// RenderPool

RenderPool::RenderPool(int workers)
{
    const int n = std::max(1, workers);
    threads_.reserve(static_cast<size_t>(n));
    try
    {
        for (int i = 0; i < n; ++i)
            threads_.emplace_back([this] { loop(); });
    }
    catch (...)
    {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : threads_)
            t.join();
        throw;
    }
}

RenderPool::~RenderPool()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    for (auto& t : threads_)
        t.join();
}

size_t RenderPool::attachedCount() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return entries_.size();
}

void RenderPool::attach(RenderScheduler* s)
{
    auto e = std::make_unique<Entry>();
    e->sched = s;
    {
        std::lock_guard<std::mutex> lk(mu_);
        entries_.push_back(std::move(e));
        ++gen_;
    }
    cv_.notify_all();
}

void RenderPool::detach(RenderScheduler* s)
{
    std::unique_lock<std::mutex> lk(mu_);
    const auto it = std::find_if(entries_.begin(), entries_.end(), [s](const std::unique_ptr<Entry>& e) { return e->sched == s; });
    if (it == entries_.end())
        return;
    Entry* e = it->get();
    e->removing = true;
    idleCv_.wait(lk, [e] { return e->inFlight == 0; });
    entries_.erase(std::find_if(entries_.begin(), entries_.end(), [e](const std::unique_ptr<Entry>& x) { return x.get() == e; }));
}

void RenderPool::notify()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        ++gen_;
    }
    cv_.notify_all();
}

void RenderPool::loop()
{
    std::unique_lock<std::mutex> lk(mu_);
    size_t rr = 0;
    while (!stop_)
    {
        // Any notify() after this read changes gen_, so the wait below cannot miss new work.
        const uint64_t gen = gen_;
        bool ran = false;
        const size_t n = entries_.size();
        for (size_t k = 0; k < n && !stop_ && !entries_.empty(); ++k)
        {
            const size_t idx = (rr + k) % entries_.size();
            Entry* e = entries_[idx].get();
            if (e->removing)
                continue;
            ++e->inFlight; // pins e: detach() waits for inFlight == 0 before erasing it
            lk.unlock();
            bool r = false;
            try
            {
                r = e->sched->runOne();
            }
            catch (...)
            {
            }
            lk.lock();
            if (--e->inFlight == 0 && e->removing)
                idleCv_.notify_all();
            if (r)
            {
                ran = true;
                rr = idx + 1; // round-robin: the next scheduler goes first next time
                break;
            }
        }
        if (!ran)
            cv_.wait(lk, [&] { return stop_ || gen_ != gen; });
    }
}

// ---------------------------------------------------------------------------------------------
// RenderScheduler

RenderScheduler::RenderScheduler(RenderCache& cache, int workers, RenderFn fn)
    : cache_(cache), fn_(std::move(fn)), ownPool_(std::make_unique<RenderPool>(workers)), pool_(ownPool_.get())
{
    pool_->attach(this);
}

RenderScheduler::RenderScheduler(RenderCache& cache, RenderPool& pool, RenderFn fn)
    : cache_(cache), fn_(std::move(fn)), pool_(&pool)
{
    pool_->attach(this);
}

RenderScheduler::~RenderScheduler()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
        for (const auto& j : jobs_)
            dropStaleLocked(j);
    }
    doneCv_.notify_all();
    pool_->detach(this); // waits for this scheduler's running render (its result is discarded)
    cache_.reclaim();
    // ownPool_ (if any) joins its threads when it is destroyed after this body.
}

/// Builds a job and its pending mark; does not touch jobs_ (so a throw leaves no scheduler state behind).
std::shared_ptr<RenderScheduler::Job> RenderScheduler::makeJobLocked(const RenderRegion& r)
{
    auto j = std::make_shared<Job>();
    j->region = r;
    j->seq = 0; // assigned on commit
    j->pendingId = cache_.beginPending(r.start, r.end);
    return j;
}

void RenderScheduler::clearFailedLocked(int64_t a, int64_t b)
{
    std::vector<Span> keep;
    keep.reserve(failedSpans_.size() + 1);
    for (const Span& f : failedSpans_)
    {
        if (!overlaps(f.a, f.b, a, b))
        {
            keep.push_back(f);
            continue;
        }
        if (f.a < a)
            keep.push_back({f.a, a});
        if (f.b > b)
            keep.push_back({b, f.b});
    }
    failedSpans_.swap(keep);
}

bool RenderScheduler::failedOverlapsLocked(int64_t a, int64_t b) const
{
    return std::any_of(failedSpans_.begin(), failedSpans_.end(), [&](const Span& f) { return overlaps(f.a, f.b, a, b); });
}

/// Flags a job stale and ends its pending mark (idempotent). Queued jobs are removed by the caller.
void RenderScheduler::dropStaleLocked(const std::shared_ptr<Job>& j) noexcept
{
    if (j->stale)
        return;
    j->stale = true;
    try
    {
        cache_.endPending(j->pendingId);
    }
    catch (...)
    {
        // Out of memory: the span stays marked pending (conservative) rather than corrupting state.
    }
}

void RenderScheduler::invalidate(RenderRegion region)
{
    region.start = std::max<int64_t>(region.start, 0);
    region.end = std::min<int64_t>(region.end, cache_.length());
    if (region.start >= region.end)
        return;

    {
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

        // Build every new job first (the only steps that can throw), then commit; on a throw the pending
        // marks begun so far are ended and the scheduler is unchanged. New marks begin before the old ones
        // end: the span never reads as idle in between.
        std::vector<std::shared_ptr<Job>> created;
        created.reserve(fresh.size() + leftovers.size());
        jobs_.reserve(jobs_.size() + fresh.size() + leftovers.size());
        try
        {
            for (const Range& r : fresh)
            {
                RenderRegion nr = region;
                nr.start = r.a;
                nr.end = r.b;
                created.push_back(makeJobLocked(nr));
            }
            for (const RenderRegion& l : leftovers)
                created.push_back(makeJobLocked(l));
        }
        catch (...)
        {
            for (const auto& j : created)
                dropStaleLocked(j);
            throw;
        }
        for (const auto& j : created) // noexcept from here (capacity reserved)
        {
            j->seq = seq_++;
            jobs_.push_back(j);
        }
        clearFailedLocked(region.start, region.end);
        for (const auto& j : superseded)
        {
            dropStaleLocked(j);
            if (!j->running)
                jobs_.erase(std::remove(jobs_.begin(), jobs_.end(), j), jobs_.end());
        }
    }
    doneCv_.notify_all();
    pool_->notify();
}

void RenderScheduler::setPriorityWindow(int64_t start, int64_t end)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        winStart_ = start;
        winEnd_ = end;
    }
    pool_->notify();
}

bool RenderScheduler::waitFor(int64_t s, int64_t e, std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lk(mu_);
    const bool idle = doneCv_.wait_for(lk, timeout, [&] {
        return std::none_of(jobs_.begin(), jobs_.end(), [&](const std::shared_ptr<Job>& j) {
            return !j->stale && overlaps(j->region.start, j->region.end, s, e);
        });
    });
    return idle && !failedOverlapsLocked(s, e);
}

void RenderScheduler::cancelAll()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& j : jobs_)
            dropStaleLocked(j);
        failedSpans_.clear();
        jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), [](const std::shared_ptr<Job>& j) { return !j->running; }),
                    jobs_.end());
    }
    doneCv_.notify_all();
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

bool RenderScheduler::runOne()
{
    std::unique_lock<std::mutex> lk(mu_);
    if (stop_)
        return false;
    std::shared_ptr<Job> job = pickLocked();
    if (!job)
        return false;
    job->running = true;
    const RenderRegion region = job->region;
    lk.unlock();

    // Nothing may escape this thread: render, then publish, both guarded.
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
    bool failed = false;
    if (!job->stale && !stop_)
    {
        try
        {
            // Under the lock: no invalidate can slip in between the stale check and the publish.
            // Superseded (a newer render already owns every sample) is success, not failure.
            failed = !ok || cache_.publishResult(region, std::move(out)) == RenderCache::PublishResult::Rejected;
        }
        catch (...)
        {
            failed = true;
        }
        if (failed)
        {
            failed_.fetch_add(1);
            try
            {
                failedSpans_.push_back({region.start, region.end});
            }
            catch (...)
            {
                // counter already records it
            }
        }
    }
    dropStaleLocked(job); // ends the pending mark if still current
    jobs_.erase(std::remove(jobs_.begin(), jobs_.end(), job), jobs_.end());
    doneCv_.notify_all();
    lk.unlock();
    out = AudioBuffer{};
    try
    {
        cache_.reclaim();
    }
    catch (...)
    {
    }
    return true;
}
} // namespace hvda
