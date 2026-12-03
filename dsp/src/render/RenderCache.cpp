#include <hvda/render/RenderCache.h>

#include <algorithm>
#include <cstring>
#include <utility>

namespace hvda
{
namespace
{
struct Span
{
    int64_t a, b;
};

/// Newer = lexicographically greater (editRev, upstreamRev).
bool newer(uint64_t e1, uint64_t u1, uint64_t e2, uint64_t u2) { return e1 != e2 ? e1 > e2 : u1 > u2; }

/// `s` minus `cut`, as up to two spans (appended to `out`).
void subtract(Span s, Span cut, std::vector<Span>& out)
{
    if (cut.b <= s.a || cut.a >= s.b)
    {
        out.push_back(s);
        return;
    }
    if (cut.a > s.a)
        out.push_back({s.a, cut.a});
    if (cut.b < s.b)
        out.push_back({cut.b, s.b});
}
} // namespace

/// Brackets one audio-thread access: the count is raised before the snapshot pointer is loaded and
/// dropped after the last use (see the class comment).
struct RenderCache::ReadGuard
{
    explicit ReadGuard(std::atomic<int>& c) noexcept : count(c) { count.fetch_add(1); }
    ~ReadGuard() { count.fetch_sub(1); }
    ReadGuard(const ReadGuard&) = delete;
    ReadGuard& operator=(const ReadGuard&) = delete;
    std::atomic<int>& count;
};

RenderCache::RenderCache(AudioBuffer original) : RenderCache(std::make_shared<const AudioBuffer>(std::move(original))) {}

RenderCache::RenderCache(std::shared_ptr<const AudioBuffer> original)
    : original_(original ? std::move(original) : std::make_shared<const AudioBuffer>()),
      length_(static_cast<int64_t>(original_->frames())), channels_(static_cast<int>(original_->data.size())),
      sampleRate_(original_->sampleRate)
{
    current_.store(new Snapshot());
}

RenderCache::~RenderCache()
{
    // The owner guarantees no reader is active at destruction; retired_ frees itself.
    delete current_.load();
}

void RenderCache::read(int64_t pos, float* const* out, int ch, int n) const noexcept
{
    if (n <= 0 || ch <= 0 || out == nullptr)
        return;
    ReadGuard guard(active_);
    const Snapshot* snap = current_.load();
    const int64_t reqA = pos, reqB = pos + n;
    const int64_t lo = std::max<int64_t>(reqA, 0), hi = std::min<int64_t>(reqB, length_);
    for (int c = 0; c < ch; ++c)
    {
        float* dst = out[c];
        if (dst == nullptr)
            continue;
        if (c >= channels_ || hi <= lo)
        {
            std::memset(dst, 0, static_cast<size_t>(n) * sizeof(float));
            continue;
        }
        if (lo > reqA)
            std::memset(dst, 0, static_cast<size_t>(lo - reqA) * sizeof(float));
        if (hi < reqB)
            std::memset(dst + (hi - reqA), 0, static_cast<size_t>(reqB - hi) * sizeof(float));
        const float* orig = original_->data[static_cast<size_t>(c)].data();
        const auto& pieces = snap->pieces;
        // First piece ending after lo.
        size_t i = static_cast<size_t>(
            std::upper_bound(pieces.begin(), pieces.end(), lo, [](int64_t v, const Piece& p) { return v < p.end; }) -
            pieces.begin());
        int64_t x = lo;
        while (x < hi)
        {
            if (i < pieces.size() && pieces[i].start <= x)
            {
                const Piece& p = pieces[i];
                const int64_t e = std::min(p.end, hi);
                const float* src = p.payload->data[static_cast<size_t>(c)].data() + (x - p.payload->start);
                std::memcpy(dst + (x - reqA), src, static_cast<size_t>(e - x) * sizeof(float));
                x = e;
                ++i;
            }
            else
            {
                const int64_t e = i < pieces.size() ? std::min(pieces[i].start, hi) : hi;
                std::memcpy(dst + (x - reqA), orig + x, static_cast<size_t>(e - x) * sizeof(float));
                x = e;
            }
        }
    }
}

bool RenderCache::isPending(int64_t s, int64_t e) const noexcept
{
    ReadGuard guard(active_);
    const Snapshot* snap = current_.load();
    for (const Pending& p : snap->pending)
        if (p.start < e && s < p.end)
            return true;
    return false;
}

uint64_t RenderCache::renderedRev(int64_t s, int64_t e) const noexcept
{
    s = std::max<int64_t>(s, 0);
    e = std::min<int64_t>(e, length_);
    if (s >= e)
        return 0;
    ReadGuard guard(active_);
    const Snapshot* snap = current_.load();
    const auto& pieces = snap->pieces;
    size_t i = static_cast<size_t>(
        std::upper_bound(pieces.begin(), pieces.end(), s, [](int64_t v, const Piece& p) { return v < p.end; }) -
        pieces.begin());
    int64_t x = s;
    uint64_t rev = UINT64_MAX;
    while (x < e)
    {
        if (i >= pieces.size() || pieces[i].start > x)
            return 0; // a gap: some of it never rendered
        rev = std::min(rev, pieces[i].editRev);
        x = pieces[i].end;
        ++i;
    }
    return rev;
}

void RenderCache::swapIn(std::unique_ptr<const Snapshot> next)
{
    const Snapshot* old = current_.exchange(next.release());
    retired_.emplace_back(old);
}

uint64_t RenderCache::beginPending(int64_t s, int64_t e)
{
    std::lock_guard<std::mutex> lk(mu_);
    auto next = std::make_unique<Snapshot>(*current_.load());
    const uint64_t id = nextPendingId_++;
    next->pending.push_back({id, s, e});
    swapIn(std::move(next));
    return id;
}

void RenderCache::endPending(uint64_t id)
{
    std::lock_guard<std::mutex> lk(mu_);
    auto next = std::make_unique<Snapshot>(*current_.load());
    auto& v = next->pending;
    const auto it = std::remove_if(v.begin(), v.end(), [id](const Pending& p) { return p.id == id; });
    if (it == v.end())
        return;
    v.erase(it, v.end());
    swapIn(std::move(next));
}

RenderCache::PublishResult RenderCache::publishResult(const RenderRegion& region, AudioBuffer&& rendered)
{
    if (region.start < 0 || region.end > length_ || region.start >= region.end)
        return PublishResult::Rejected;
    if (static_cast<int>(rendered.data.size()) != channels_)
        return PublishResult::Rejected;
    for (const auto& ch : rendered.data)
        if (static_cast<int64_t>(ch.size()) != region.end - region.start)
            return PublishResult::Rejected;

    auto payload = std::make_shared<Payload>();
    payload->start = region.start;
    payload->data = std::move(rendered.data);

    std::lock_guard<std::mutex> lk(mu_);
    const Snapshot& cur = *current_.load();
    auto next = std::make_unique<Snapshot>();
    next->pending = cur.pending;

    // Parts of the region still owned by a newer render are not overwritten.
    std::vector<Span> accepted{{region.start, region.end}};
    for (const Piece& p : cur.pieces)
    {
        if (p.end <= region.start || p.start >= region.end)
            continue;
        if (!newer(p.editRev, p.upstreamRev, region.editRev, region.upstreamRev))
            continue;
        std::vector<Span> rest;
        for (const Span& s : accepted)
            subtract(s, {p.start, p.end}, rest);
        accepted.swap(rest);
    }
    if (accepted.empty())
        return PublishResult::Superseded;

    // Existing pieces minus what the new render replaces, plus the new pieces.
    std::vector<Piece> merged;
    merged.reserve(cur.pieces.size() + accepted.size() + 2);
    for (const Piece& p : cur.pieces)
    {
        std::vector<Span> keep{{p.start, p.end}};
        for (const Span& s : accepted)
        {
            std::vector<Span> rest;
            for (const Span& k : keep)
                subtract(k, s, rest);
            keep.swap(rest);
        }
        for (const Span& k : keep)
        {
            Piece q = p;
            q.start = k.a;
            q.end = k.b;
            merged.push_back(std::move(q));
        }
    }
    for (const Span& s : accepted)
    {
        Piece q;
        q.start = s.a;
        q.end = s.b;
        q.editRev = region.editRev;
        q.upstreamRev = region.upstreamRev;
        q.payload = payload;
        merged.push_back(std::move(q));
    }
    std::sort(merged.begin(), merged.end(), [](const Piece& a, const Piece& b) { return a.start < b.start; });
    next->pieces = std::move(merged);
    swapIn(std::move(next));
    return PublishResult::Published;
}

void RenderCache::reclaim()
{
    std::lock_guard<std::mutex> lk(mu_);
    // Everything on the list was swapped out before this load; a zero here means every reader that
    // could have held one of them (it incremented before the swap) has finished.
    if (active_.load() == 0)
        retired_.clear();
}

size_t RenderCache::retiredCount() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return retired_.size();
}
} // namespace hvda
