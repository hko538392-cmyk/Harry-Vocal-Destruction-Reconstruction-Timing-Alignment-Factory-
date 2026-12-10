#include <hvda/plugin/ControllerCore.h>

#include <hvda/persist/FileSystem.h>
#include <hvda/render/RenderUnits.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>
#include <utility>

namespace hvda::plugin
{
namespace
{
constexpr double kRampSec = 0.010; ///< pitch ramp either side of an edited note

bool keyIsZero(const std::array<uint8_t, 16>& k)
{
    return std::all_of(k.begin(), k.end(), [](uint8_t b) { return b == 0; });
}

RenderInputs inputsFor(const AnalysedSource& an)
{
    RenderInputs in;
    in.source = an.audio.get();
    in.track = &an.track;
    in.segments = &an.segments;
    in.marks = &an.marks;
    return in;
}
} // namespace

ModRender::~ModRender()
{
    scheduler.reset(); // joins this modification's running render before the cache goes
}

ControllerCore::ControllerCore(Config cfg) : cfg_(std::move(cfg))
{
    if (!cfg_.mirrorRoot.empty())
    {
        FileSystem* fs = cfg_.fs;
        if (fs == nullptr)
        {
            ownFs_ = std::make_unique<PosixFileSystem>();
            fs = ownFs_.get();
        }
        const Clock* clock = cfg_.clock;
        if (clock == nullptr)
        {
            ownClock_ = std::make_unique<SteadyClock>();
            clock = ownClock_.get();
        }
        mirror_ = std::make_unique<SessionMirror>(cfg_.mirrorRoot, *fs, *clock, cfg_.mirrorDebounce);
    }
    pool_ = std::make_unique<RenderPool>(std::max(1, cfg_.renderWorkers));
    const int n = std::max(1, cfg_.analysisWorkers);
    workers_.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        workers_.emplace_back([this] { analysisLoop(); });
}

ControllerCore::~ControllerCore()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        stopping_ = true;
        for (auto& s : sources_)
            s.second->gen.fetch_add(1); // cancels running jobs at their next check
    }
    queueCv_.notify_all();
    for (auto& t : workers_)
        t.join();
    try
    {
        flushMirror();
    }
    catch (...)
    {
    }
    std::vector<std::shared_ptr<ModHandle>> handles;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& m : mods_)
            handles.push_back(m.second);
    }
    for (auto& h : handles)
        h->render_.publish(nullptr);
    // Every renderer must be gone before the document controller (ARA); still, never let a retired
    // scheduler outlive the pool: wait (bounded) for any straggling reader.
    for (auto& h : handles)
        for (int i = 0; i < 2000 && (h->render_.reclaim(), h->render_.retiredCount() != 0); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// ---------------------------------------------------------------------------------------------
// notifications

void ControllerCore::notifySource(const std::string& id) const
{
    uiGeneration_.fetch_add(1);
    if (cfg_.onSourceStatus)
    {
        try
        {
            cfg_.onSourceStatus(id);
        }
        catch (...)
        {
        }
    }
}

void ControllerCore::notifyMod(const std::string& id) const
{
    uiGeneration_.fetch_add(1);
    if (cfg_.onModificationChanged)
    {
        try
        {
            cfg_.onModificationChanged(id);
        }
        catch (...)
        {
        }
    }
}

void ControllerCore::reclaimAll()
{
    std::vector<std::shared_ptr<ModHandle>> handles;
    {
        std::lock_guard<std::mutex> lk(mu_);
        handles.reserve(mods_.size());
        for (auto& m : mods_)
            handles.push_back(m.second);
    }
    for (auto& h : handles)
        h->render_.reclaim();
}

// ---------------------------------------------------------------------------------------------
// sources

void ControllerCore::sourceCreated(const SourceDesc& desc)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& slot = sources_[desc.persistentId];
        if (!slot)
            slot = std::make_shared<Source>();
        slot->desc = desc;
        slot->destroyed = false;
    }
    notifySource(desc.persistentId);
}

bool ControllerCore::rekeySource(const std::string& from, const std::string& to)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (from == to)
            return sources_.count(from) != 0;
        auto it = sources_.find(from);
        if (it == sources_.end() || sources_.count(to) != 0)
            return false;
        std::shared_ptr<Source> s = it->second;
        sources_.erase(it);
        s->desc.persistentId = to; // a running job matches its modifications by this, not by its queued id
        sources_[to] = s;
        for (auto& q : queue_)
            if (q == from)
                q = to;
        for (auto& m : mods_)
            if (m.second->sourceId_ == from)
                m.second->sourceId_ = to;
        model_.renameSource(from, to);
        mirrorDirty_ = true;
        stateCv_.notify_all();
    }
    notifySource(to);
    return true;
}

void ControllerCore::sourceDestroyed(const std::string& sourceId)
{
    std::shared_ptr<Source> s;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = sources_.find(sourceId);
        if (it == sources_.end())
            return;
        s = it->second;
        s->destroyed = true;
        s->gen.fetch_add(1);
        s->hasReader = false;
        s->readable.store(false);
        sources_.erase(it);
        stateCv_.notify_all();
    }
    std::lock_guard<std::mutex> rl(s->readerMu);
    s->reader.reset();
}

void ControllerCore::requestLocked(const std::shared_ptr<Source>& s)
{
    if (s->destroyed || stopping_)
        return;
    if (s->running)
    {
        s->requeue = true;
        return;
    }
    if (s->queued)
        return;
    if (!s->hasReader)
    {
        s->state = AnalysisState::WaitingForAccess;
        return;
    }
    s->queued = true;
    s->state = AnalysisState::Queued;
    s->progress.store(0.0f);
    queue_.push_back(s->desc.persistentId);
    queueCv_.notify_one();
}

void ControllerCore::sampleAccessChanged(const std::string& sourceId, bool enabled, std::shared_ptr<SourceReader> reader)
{
    std::shared_ptr<Source> s;
    const bool on = enabled && reader != nullptr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = sources_.find(sourceId);
        if (it == sources_.end())
            return;
        s = it->second;
        s->hasReader = on;
        s->readable.store(on);
    }
    {
        // Disabling blocks until the worker's current read call (if any) has returned.
        std::lock_guard<std::mutex> rl(s->readerMu);
        s->reader = on ? std::move(reader) : nullptr;
    }
    if (on)
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!s->audio || !s->analysis)
            requestLocked(s);
    }
    notifySource(sourceId);
}

void ControllerCore::sourceContentChanged(const std::string& sourceId)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = sources_.find(sourceId);
        if (it == sources_.end())
            return;
        auto s = it->second;
        s->gen.fetch_add(1);
        s->audio.reset();
        s->analysis.reset();
        s->hash.reset();
        s->expectedHash.reset(); // the host changed it on purpose: the stored hash no longer applies
        s->hashMismatch = false;
        s->progress.store(0.0f);
        for (auto& m : mods_)
            if (m.second->sourceId() == sourceId)
                m.second->render_.publish(nullptr); // silence, never stale audio
        if (!s->running)
            s->state = AnalysisState::WaitingForAccess;
        requestLocked(s);
        stateCv_.notify_all();
    }
    reclaimAll();
    notifySource(sourceId);
}

void ControllerCore::requestAnalysis(const std::string& sourceId)
{
    std::lock_guard<std::mutex> lk(mu_);
    auto it = sources_.find(sourceId);
    if (it != sources_.end() && (!it->second->audio || !it->second->analysis))
        requestLocked(it->second);
}

void ControllerCore::refreshSource(const std::string& sourceId)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = sources_.find(sourceId);
        if (it == sources_.end())
            return;
        it->second->keepWhileRefreshing = true;
        requestLocked(it->second);
    }
    notifySource(sourceId);
}

// ---------------------------------------------------------------------------------------------
// analysis workers

void ControllerCore::analysisLoop()
{
    std::unique_lock<std::mutex> lk(mu_);
    for (;;)
    {
        queueCv_.wait(lk, [&] { return stopping_ || !queue_.empty(); });
        if (stopping_)
            return;
        const std::string id = queue_.front();
        queue_.pop_front();
        ++activeJobs_;
        lk.unlock();
        try
        {
            runJob(id);
        }
        catch (...)
        {
        }
        try
        {
            reclaimAll();
        }
        catch (...)
        {
        }
        lk.lock();
        --activeJobs_;
        stateCv_.notify_all();
    }
}

void ControllerCore::runJob(const std::string& sourceId)
{
    std::shared_ptr<Source> s;
    uint64_t gen = 0;
    SourceDesc desc;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = sources_.find(sourceId);
        if (it == sources_.end())
            return;
        s = it->second;
        s->queued = false;
        if (s->destroyed)
            return;
        s->running = true;
        gen = s->gen.load();
        s->state = AnalysisState::Reading;
        s->progress.store(0.0f);
        desc = s->desc;
    }
    notifySource(sourceId);

    // Ends the job: `result` applies only if nothing superseded it; a pending re-request runs next.
    const auto finish = [&](AnalysisState result) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            s->running = false;
            if (s->gen.load() == gen)
                s->state = result;
            else if (s->state != AnalysisState::Ready)
                s->state = AnalysisState::WaitingForAccess;
            if (s->requeue)
            {
                s->requeue = false;
                requestLocked(s);
            }
            stateCv_.notify_all();
        }
        notifySource(sourceId);
    };

    // 1. Read the whole source into one shared buffer (the only copy, shared by every modification).
    const int ch = std::max(1, desc.channels);
    const int64_t len = std::max<int64_t>(0, desc.length);
    auto buf = std::make_shared<AudioBuffer>();
    try
    {
        buf->sampleRate = desc.sampleRate;
        buf->channels = ch;
        buf->data.assign(static_cast<size_t>(ch), std::vector<float>(static_cast<size_t>(len), 0.0f));
    }
    catch (...)
    {
        finish(AnalysisState::Failed);
        return;
    }
    std::vector<float*> ptrs(static_cast<size_t>(ch));
    const int64_t chunk = std::max<int64_t>(1024, cfg_.readChunkFrames);
    float lastNotified = 0.0f;
    for (int64_t pos = 0; pos < len; pos += chunk)
    {
        if (s->gen.load() != gen)
        {
            finish(AnalysisState::WaitingForAccess);
            return;
        }
        const int64_t n = std::min(chunk, len - pos);
        for (int c = 0; c < ch; ++c)
            ptrs[static_cast<size_t>(c)] = buf->data[static_cast<size_t>(c)].data() + pos;
        bool ok = false;
        {
            std::lock_guard<std::mutex> rl(s->readerMu);
            if (!s->reader || !s->readable.load())
            {
                finish(AnalysisState::WaitingForAccess); // access withdrawn mid-read: retried on re-enable
                return;
            }
            try
            {
                ok = s->reader->read(pos, n, ptrs.data(), ch);
            }
            catch (...)
            {
                ok = false;
            }
        }
        if (!ok)
        {
            finish(AnalysisState::Failed);
            return;
        }
        const float p = 0.25f * static_cast<float>(pos + n) / static_cast<float>(len);
        s->progress.store(p);
        if (p - lastNotified >= 0.02f)
        {
            lastNotified = p;
            notifySource(sourceId);
        }
    }

    // 2. Content hash (on this worker, after access was enabled; never during restore).
    const ContentHash hash = contentHash(*buf);
    std::shared_ptr<const AudioBuffer> audio = std::move(buf);
    {
        std::unique_lock<std::mutex> lk(mu_);
        if (s->gen.load() != gen || s->destroyed)
        {
            lk.unlock();
            finish(AnalysisState::WaitingForAccess);
            return;
        }
        // refreshSource(): the previous samples + analysis keep playing until the new analysis is ready.
        const bool keep = s->keepWhileRefreshing && s->audio && s->analysis;
        if (!keep)
            s->audio = audio;
        s->hash = hash;
        ++s->loads;
        if (s->expectedHash && *s->expectedHash != hash)
        {
            // Never drop edits: keep them, flag the source, offer recovery.
            s->hashMismatch = true;
            recoveryReasons_ |= kRecoveryHashMismatch;
        }
        s->state = AnalysisState::Analysing;
        s->progress.store(0.25f);
        updateSessionKeyLocked();
        if (!keep)
            for (auto& m : mods_)
                if (m.second->sourceId() == s->desc.persistentId) // current id (the source may have been rekeyed)
                    publishRenderLocked(*m.second, s); // original audio plays from here on
        stateCv_.notify_all();
    }
    notifySource(sourceId);
    reclaimAll();

    // 3. Analysis (pitch track, segments, marks, notes).
    std::optional<AnalysedSource> an;
    try
    {
        an = analyseSource(
            audio, hash,
            [&](float p) {
                s->progress.store(p);
                if (p - lastNotified >= 0.02f)
                {
                    lastNotified = p;
                    notifySource(sourceId);
                }
                return s->gen.load() == gen && !s->destroyed;
            },
            0.25f, 1.0f);
    }
    catch (...)
    {
        finish(AnalysisState::Failed);
        return;
    }
    if (!an)
    {
        finish(AnalysisState::WaitingForAccess);
        return;
    }
    {
        std::unique_lock<std::mutex> lk(mu_);
        if (s->gen.load() != gen || s->destroyed)
        {
            lk.unlock();
            finish(AnalysisState::WaitingForAccess);
            return;
        }
        s->audio = audio; // (already, unless a refresh kept the previous samples until now)
        s->analysis = std::make_shared<const AnalysedSource>(std::move(*an));
        s->progress.store(1.0f);
        for (auto& m : mods_)
            if (m.second->sourceId() == s->desc.persistentId)
                publishRenderLocked(*m.second, s);
    }
    finish(AnalysisState::Ready);
}

void ControllerCore::updateSessionKeyLocked()
{
    if (sessionKey_ || sources_.empty())
        return;
    std::vector<std::pair<std::string, std::array<uint8_t, 32>>> hashes;
    for (const auto& s : sources_)
    {
        if (!s.second->hash)
            return;
        hashes.emplace_back(s.first, *s.second->hash);
    }
    sessionKey_ = sessionKeyFor(hashes);
}

// ---------------------------------------------------------------------------------------------
// render state

std::shared_ptr<const PitchMap> ControllerCore::pitchMapLocked(const std::string& modId, const AnalysedSource& an) const
{
    auto map = std::make_shared<PitchMap>();
    if (!model_.contains(modId))
        return map;
    NoteEditStore store = NoteEditStore::fromEditList(model_.editsFor(modId));
    store.rebind(an.notes);
    std::vector<NoteEdit> edits;
    for (const auto& b : store.edits())
        if (b.edit.pitchCents != 0.0f && b.edit.anchor.end > b.edit.anchor.start)
            edits.push_back(b.edit); // unbound edits still apply at their stored anchor (never dropped)
    std::sort(edits.begin(), edits.end(), [](const NoteEdit& x, const NoteEdit& y) { return x.anchor.start < y.anchor.start; });
    const double sr = an.audio ? an.audio->sampleRate : 48000.0;
    const int64_t r = std::max<int64_t>(1, std::llround(kRampSec * sr));
    auto& k = map->cents;
    int64_t lastEnd = 0;
    bool first = true;
    for (const NoteEdit& e : edits)
    {
        const int64_t a = e.anchor.start, b = e.anchor.end;
        if (!first && a < lastEnd)
            continue; // overlapping (unbound) edit: the earlier one wins
        if (first)
            k.emplace_back(a - r, 0.0f);
        else if (a - lastEnd > 2 * r)
        {
            k.emplace_back(lastEnd - 1 + r, 0.0f);
            k.emplace_back(a - r, 0.0f);
        }
        k.emplace_back(a, e.pitchCents);
        if (b - 1 > a)
            k.emplace_back(b - 1, e.pitchCents);
        lastEnd = b;
        first = false;
    }
    if (!first)
        k.emplace_back(lastEnd - 1 + r, 0.0f);
    return map;
}

void ControllerCore::publishRenderLocked(ModHandle& h, const std::shared_ptr<Source>& s)
{
    if (!s || !s->audio)
    {
        h.render_.publish(nullptr);
        return;
    }
    auto mr = std::make_unique<ModRender>();
    mr->audio = s->audio;
    mr->analysis = s->analysis;
    mr->cache = std::make_unique<RenderCache>(s->audio);
    if (mr->analysis)
    {
        mr->pitch = pitchMapLocked(h.id(), *mr->analysis);
        ModRender* raw = mr.get();
        RenderOverride override = cfg_.renderOverride;
        mr->scheduler = std::make_unique<RenderScheduler>(
            *mr->cache, *pool_, [raw, override](const RenderRegion& region, AudioBuffer& out) {
                std::shared_ptr<const PitchMap> pitch;
                {
                    std::lock_guard<std::mutex> lk(raw->inputsMu);
                    pitch = raw->pitch;
                }
                const AnalysedSource& an = *raw->analysis;
                if (override)
                {
                    RenderJobInputs ji;
                    ji.source = &an;
                    if (pitch)
                        ji.pitch = *pitch;
                    override(ji, region, out);
                    return;
                }
                RenderInputs in = inputsFor(an);
                if (pitch)
                    in.pitch = *pitch;
                renderUnit(in, region, out);
            });
    }
    const bool analysed = mr->analysis != nullptr;
    h.render_.publish(std::move(mr));
    if (analysed)
        refreshModLocked(h.id(), 0, 0, true);
}

void ControllerCore::refreshModLocked(const std::string& modId, int64_t a, int64_t b, bool whole)
{
    auto it = mods_.find(modId);
    if (it == mods_.end() || !model_.contains(modId))
        return;
    ModRender* mr = it->second->render_.peek();
    if (mr == nullptr || !mr->scheduler || !mr->analysis)
        return;
    const AnalysedSource& an = *mr->analysis;
    auto pitch = pitchMapLocked(modId, an);
    {
        std::lock_guard<std::mutex> lk(mr->inputsMu);
        mr->pitch = pitch;
    }
    std::vector<std::pair<int64_t, int64_t>> ranges;
    if (whole)
    {
        for (const EditOp& op : model_.editsFor(modId).ops())
            ranges.emplace_back(op.range.start, op.range.end);
    }
    else
        ranges.emplace_back(a, b);
    const double sr = an.audio ? an.audio->sampleRate : 48000.0;
    const int64_t r = std::max<int64_t>(1, std::llround(kRampSec * sr));
    const int64_t len = mr->cache->length();
    const uint64_t rev = model_.revision(); // monotone, so later invalidates always win
    const RenderInputs in = inputsFor(an);
    for (const auto& [ra, rb] : ranges)
    {
        if (rb <= ra)
            continue;
        const int64_t lo = std::clamp<int64_t>(ra - r, 0, len), hi = std::clamp<int64_t>(rb + r, 0, len);
        if (lo >= hi)
            continue;
        // Everything whose render reads [lo, hi): the padded, run-closed render context.
        const auto [cs, ce] = renderContext(in, lo, hi);
        for (const auto& [ua, ub] : splitAtRunBounds(an.segments, cs, ce))
            mr->scheduler->invalidate({modId, ua, ub, rev, 0});
    }
}

void ControllerCore::refreshGroupLocked(const std::string& modId, int64_t a, int64_t b, bool whole)
{
    editGen_.fetch_add(1);
    const std::string group = model_.sharedGroupId(modId);
    for (auto& m : mods_)
        if (model_.contains(m.first) && model_.sharedGroupId(m.first) == group)
            refreshModLocked(m.first, a, b, whole);
}

// ---------------------------------------------------------------------------------------------
// modifications and edits

std::shared_ptr<ModHandle> ControllerCore::modificationCreated(const std::string& modId, const std::string& sourceId,
                                                               const std::optional<std::string>& cloneOf)
{
    std::lock_guard<std::mutex> lk(mu_);
    model_.onModificationCreated(modId, sourceId, cloneOf);
    auto& h = mods_[modId];
    if (!h)
        h = std::make_shared<ModHandle>(modId, sourceId);
    mirrorDirty_ = true;
    auto s = sources_.find(sourceId);
    if (s != sources_.end())
        publishRenderLocked(*h, s->second);
    return h;
}

void ControllerCore::modificationDestroyed(const std::string& modId)
{
    std::shared_ptr<ModHandle> h;
    std::optional<SessionState> unmirrored;
    {
        std::lock_guard<std::mutex> lk(mu_);
        // A host also destroys every modification to close a document, so a destruction is never a reason
        // to write the mirror: only what was still unmirrored before it goes there.
        unmirrored = takeMirrorSnapshotLocked();
        model_.onModificationDestroyed(modId);
        auto it = mods_.find(modId);
        if (it != mods_.end())
        {
            h = it->second;
            mods_.erase(it);
        }
    }
    if (unmirrored)
        mirror_->noteChanged(*unmirrored);
    if (h)
    {
        h->render_.publish(nullptr);
        h->render_.reclaim();
    }
}

bool ControllerCore::rekeyModification(const std::string& from, const std::string& to)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (from == to)
            return mods_.count(from) != 0;
        auto it = mods_.find(from);
        if (it == mods_.end() || mods_.count(to) != 0)
            return false;
        std::shared_ptr<ModHandle> h = it->second;
        mods_.erase(it);
        h->id_ = to;
        mods_[to] = h;
        model_.renameModification(from, to);
        mirrorDirty_ = true;
    }
    notifyMod(to);
    return true;
}

uint64_t ControllerCore::applyEdit(const std::string& modId, EditOp op)
{
    uint64_t seq = 0;
    std::vector<std::string> changed;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!model_.contains(modId))
            return 0;
        const SampleRange range = op.range;
        seq = model_.editsFor(modId).append(std::move(op));
        mirrorDirty_ = true;
        refreshGroupLocked(modId, range.start, range.end, false);
        const std::string group = model_.sharedGroupId(modId);
        for (auto& m : mods_)
            if (model_.contains(m.first) && model_.sharedGroupId(m.first) == group)
                changed.push_back(m.first);
    }
    for (const auto& id : changed)
        notifyMod(id);
    return seq;
}

bool ControllerCore::undo(const std::string& modId)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!model_.contains(modId))
            return false;
        EditList& l = model_.editsFor(modId);
        if (l.ops().empty())
            return false;
        const SampleRange range = l.ops().back().range;
        l.undo();
        mirrorDirty_ = true;
        refreshGroupLocked(modId, range.start, range.end, false);
    }
    notifyMod(modId);
    return true;
}

bool ControllerCore::redo(const std::string& modId)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!model_.contains(modId))
            return false;
        EditList& l = model_.editsFor(modId);
        if (l.redoOps().empty())
            return false;
        const SampleRange range = l.redoOps().back().range;
        l.redo();
        mirrorDirty_ = true;
        refreshGroupLocked(modId, range.start, range.end, false);
    }
    notifyMod(modId);
    return true;
}

bool ControllerCore::isPreservingSourceSignal(const std::string& modId) const
{
    std::lock_guard<std::mutex> lk(mu_);
    return !model_.contains(modId) || model_.editsFor(modId).ops().empty();
}

// ---------------------------------------------------------------------------------------------
// persistence

std::optional<SessionState> ControllerCore::snapshotLocked(const std::function<bool(const std::string&)>& include) const
{
    SessionState st = model_.snapshot();
    if (include)
    {
        std::vector<ModificationState> kept;
        kept.reserve(st.modifications.size());
        for (auto& m : st.modifications)
            if (include(m.modPersistentId))
                kept.push_back(std::move(m));
        st.modifications = std::move(kept);
    }
    if (sessionKey_)
        st.sessionKey = *sessionKey_;
    st.sessionBlob = sessionBlob_;
    if (!cfg_.sourceHashes)
        return st;
    std::set<std::string> srcIds;
    for (const auto& m : st.modifications)
        srcIds.insert(m.sourcePersistentId);
    for (const auto& id : srcIds)
    {
        auto it = sources_.find(id);
        if (it == sources_.end())
            continue;
        const Source& s = *it->second;
        // A hash computed from the samples wins; before that, round-trip the one the blob carried.
        if (s.hash)
            st.sourceHashes.emplace_back(id, *s.hash);
        else if (s.expectedHash)
            st.sourceHashes.emplace_back(id, *s.expectedHash);
    }
    return st;
}

std::vector<uint8_t> ControllerCore::store(const std::function<bool(const std::string&)>& includeModification)
{
    std::optional<SessionState> st;
    bool corrupt = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        st = snapshotLocked(includeModification);
        corrupt = std::exchange(corruptNextStore_, false);
    }
    std::vector<uint8_t> bytes = encode(*st);
    if (corrupt && bytes.size() > 24)
        bytes[16 + (bytes.size() - 24) / 2] ^= 0xA5; // inside the payload: the checksum no longer matches
    return bytes;
}

RestoreReport ControllerCore::restore(const uint8_t* data, size_t size, const RestoreMapping& mapping)
{
    RestoreReport rep;
    DecodeResult res = decode(data, size);
    rep.status = res.status;
    if ((res.status != DecodeStatus::Ok && res.status != DecodeStatus::Migrated) || !res.state)
    {
        // Keep whatever edits are live; offer the mirror.
        std::lock_guard<std::mutex> lk(mu_);
        recoveryReasons_ |= kRecoveryDecodeFailed;
        mirrorLookupPending_ = mirror_ != nullptr && !mapping.filtered; // no key in the blob: look it up later
        rep.reasons = recoveryReasons_;
        rep.recoveryAvailable = true;
        return rep;
    }
    const SessionState& st = *res.state;

    // Mirror I/O outside the model lock. A newer mirror revision is captured now, so later mirror
    // writes cannot overwrite the state on offer.
    std::optional<SessionState> candidate;
    bool mirrorNewer = false;
    if (mirror_ && !keyIsZero(st.sessionKey))
    {
        auto latest = mirror_->recover(st.sessionKey);
        // An empty mirror has nothing to recover (earlier builds wrote one on every close).
        if (latest && latest->revision > st.revision && !latest->modifications.empty())
        {
            mirrorNewer = true;
            candidate = std::move(latest);
        }
    }

    const auto modMap = [&](const std::string& id) -> std::optional<std::string> {
        return mapping.modification ? mapping.modification(id) : std::optional<std::string>(id);
    };
    const auto srcMap = [&](const std::string& id) -> std::optional<std::string> {
        return mapping.source ? mapping.source(id) : std::optional<std::string>(id);
    };
    std::vector<std::string> restoredMods;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (mirrorNewer)
        {
            recoveryReasons_ |= kRecoveryMirrorNewer;
            if (candidate)
            {
                recoveryCandidate_ = candidate;
                recoveryRevision_ = candidate->revision;
                // The host's filter only lives for this call: keep its answers for acceptRecovery().
                recoveryModMap_.clear();
                recoverySrcMap_.clear();
                for (const auto& m : candidate->modifications)
                {
                    if (auto live = modMap(m.modPersistentId))
                        recoveryModMap_[m.modPersistentId] = *live;
                    if (auto live = srcMap(m.sourcePersistentId))
                        recoverySrcMap_[m.sourcePersistentId] = *live;
                }
            }
        }
        // A filtered restore imports objects from another document: its key names that document's mirror.
        if (!mapping.filtered)
            mirrorLookupPending_ = false; // this blob carries the key
        if (!mapping.filtered && !keyIsZero(st.sessionKey))
            sessionKey_ = st.sessionKey;
        if (!mapping.filtered)
            sessionBlob_ = st.sessionBlob;
        // Modification and source ids are separate namespaces (a source may share a modification's id).
        IdRemaps remaps;
        remaps.modification = [&](const std::string& id) { return modMap(id).value_or(id); };
        remaps.source = [&](const std::string& id) { return srcMap(id).value_or(id); };
        // The edits being replaced were rendered into the cache: their ranges must be re-rendered too, or a
        // restore that removes an edit keeps playing it.
        std::vector<std::tuple<std::string, int64_t, int64_t>> replaced;
        for (const auto& m : st.modifications)
            if (auto live = modMap(m.modPersistentId); live && model_.contains(*live))
                for (const EditOp& op : model_.editsFor(*live).ops())
                    replaced.emplace_back(*live, op.range.start, op.range.end);
        model_.restore(st, remaps, [&](const std::string& archivedId) { return modMap(archivedId).has_value(); });
        model_.advanceRevisionTo(st.revision); // never below the blob's: a later store must not look older
        for (const auto& m : st.modifications)
            if (auto live = modMap(m.modPersistentId))
                restoredMods.push_back(*live);
        for (const auto& [archivedSrc, h] : st.sourceHashes)
        {
            if (!cfg_.sourceHashes)
                break;
            const auto live = srcMap(archivedSrc);
            if (!live)
                continue;
            auto it = sources_.find(*live);
            if (it == sources_.end())
                continue;
            Source& s = *it->second;
            s.expectedHash = h;
            if (s.hash && *s.hash != h) // only compared here when already computed; never computed here
            {
                s.hashMismatch = true;
                recoveryReasons_ |= kRecoveryHashMismatch;
            }
        }
        for (const auto& [id, ra, rb] : replaced)
            refreshGroupLocked(id, ra, rb, false);
        for (const auto& id : restoredMods)
            refreshGroupLocked(id, 0, 0, true); // takes sharing the edits change with it, restored or not
        rep.applied = true;
        rep.modificationsRestored = restoredMods.size();
        rep.reasons = recoveryReasons_;
        rep.recoveryAvailable = recoveryReasons_ != kRecoveryNone;
    }
    for (const auto& id : restoredMods)
        notifyMod(id);
    return rep;
}

bool ControllerCore::recoveryAvailable() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return recoveryReasons_ != kRecoveryNone;
}

uint32_t ControllerCore::recoveryReasons() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return recoveryReasons_;
}

bool ControllerCore::hasRecoveryCandidate() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return recoveryCandidate_.has_value();
}

std::optional<SessionState> ControllerCore::recoveryCandidate() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return recoveryCandidate_;
}

bool ControllerCore::acceptRecovery()
{
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!recoveryCandidate_)
            return false;
        const SessionState& cand = *recoveryCandidate_;
        const auto liveMod = [&](const std::string& archived) -> const std::string* {
            auto it = recoveryModMap_.find(archived);
            return it != recoveryModMap_.end() && mods_.count(it->second) != 0 ? &it->second : nullptr;
        };
        bool any = false;
        for (const auto& m : cand.modifications)
            any = any || liveMod(m.modPersistentId) != nullptr;
        if (!any)
            return false; // nothing would be restored: keep the offer, report failure
        IdRemaps remaps;
        remaps.modification = [&](const std::string& id) {
            auto it = recoveryModMap_.find(id);
            return it != recoveryModMap_.end() ? it->second : id;
        };
        remaps.source = [&](const std::string& id) {
            auto it = recoverySrcMap_.find(id);
            return it != recoverySrcMap_.end() ? it->second : id;
        };
        remaps.replaceLiveEdits = true; // the user chose the copy over what is live, edits shared with clones too
        model_.restore(cand, remaps, [&](const std::string& id) { return liveMod(id) != nullptr; });
        // Past the mirror's revision: once saved, this mirror state is no longer "newer".
        model_.advanceRevisionTo(std::max(cand.revision, recoveryRevision_) + 1);
        recoveryCandidate_.reset();
        recoveryModMap_.clear();
        recoverySrcMap_.clear();
        recoveryReasons_ = kRecoveryNone;
        mirrorDirty_ = true;
        for (auto& m : mods_)
        {
            refreshModLocked(m.first, 0, 0, true);
            ids.push_back(m.first);
        }
    }
    for (const auto& id : ids)
        notifyMod(id);
    return true;
}

void ControllerCore::dismissRecovery()
{
    std::lock_guard<std::mutex> lk(mu_);
    if (recoveryCandidate_)
    {
        // Saving (even without an edit) now writes a revision past the dismissed mirror state.
        model_.advanceRevisionTo(std::max(recoveryCandidate_->revision, recoveryRevision_) + 1);
        mirrorDirty_ = true;
    }
    recoveryReasons_ = kRecoveryNone;
    mirrorLookupPending_ = false; // a copy not found yet is dismissed with the rest
    recoveryCandidate_.reset();
    recoveryModMap_.clear();
    recoverySrcMap_.clear();
}

void ControllerCore::corruptNextStore()
{
    std::lock_guard<std::mutex> lk(mu_);
    corruptNextStore_ = true;
}

std::optional<SessionState> ControllerCore::takeMirrorSnapshotLocked()
{
    if (!mirror_ || !mirrorDirty_ || !sessionKey_)
        return std::nullopt;
    mirrorDirty_ = false;
    return snapshotLocked({});
}

void ControllerCore::resolveMirrorLookup()
{
    std::array<uint8_t, 16> key{};
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!mirrorLookupPending_ || !mirror_ || !sessionKey_)
            return;
        key = *sessionKey_;
        mirrorLookupPending_ = false;
    }
    auto latest = mirror_->recover(key);
    if (!latest || latest->modifications.empty())
        return;
    std::lock_guard<std::mutex> lk(mu_);
    if (recoveryCandidate_)
        return; // a restore since then already put one on offer
    // There was no blob to ask the host's restore filter about, so archived ids are taken as live ids.
    recoveryModMap_.clear();
    recoverySrcMap_.clear();
    for (const auto& m : latest->modifications)
    {
        if (mods_.count(m.modPersistentId) != 0)
            recoveryModMap_[m.modPersistentId] = m.modPersistentId;
        if (sources_.count(m.sourcePersistentId) != 0)
            recoverySrcMap_[m.sourcePersistentId] = m.sourcePersistentId;
    }
    recoveryRevision_ = latest->revision;
    recoveryCandidate_ = std::move(latest);
    recoveryReasons_ |= kRecoveryMirrorNewer;
}

void ControllerCore::tick()
{
    resolveMirrorLookup();
    std::optional<SessionState> st;
    {
        std::lock_guard<std::mutex> lk(mu_);
        st = takeMirrorSnapshotLocked();
    }
    if (mirror_)
    {
        if (st)
            mirror_->noteChanged(*st);
        mirror_->tick();
    }
    reclaimAll();
}

void ControllerCore::flushMirror()
{
    resolveMirrorLookup();
    std::optional<SessionState> st;
    {
        std::lock_guard<std::mutex> lk(mu_);
        st = takeMirrorSnapshotLocked();
    }
    if (mirror_)
    {
        if (st)
            mirror_->noteChanged(*st);
        mirror_->flushNow();
    }
}

// ---------------------------------------------------------------------------------------------
// queries

SourceStatus ControllerCore::sourceStatus(const std::string& sourceId) const
{
    std::lock_guard<std::mutex> lk(mu_);
    SourceStatus st;
    auto it = sources_.find(sourceId);
    if (it == sources_.end())
        return st;
    const Source& s = *it->second;
    st.state = s.state;
    st.progress = s.progress.load();
    st.audioLoaded = s.audio != nullptr;
    st.hashKnown = s.hash.has_value();
    st.hashMismatch = s.hashMismatch;
    st.loads = s.loads;
    return st;
}

std::vector<CrudeNote> ControllerCore::notesFor(const std::string& modId) const
{
    std::lock_guard<std::mutex> lk(mu_);
    auto m = mods_.find(modId);
    if (m == mods_.end())
        return {};
    auto s = sources_.find(m->second->sourceId());
    if (s == sources_.end() || !s->second->analysis)
        return {};
    return s->second->analysis->notes;
}

std::shared_ptr<const AnalysedSource> ControllerCore::analysisFor(const std::string& modId) const
{
    std::lock_guard<std::mutex> lk(mu_);
    auto m = mods_.find(modId);
    if (m == mods_.end())
        return nullptr;
    auto s = sources_.find(m->second->sourceId());
    return s == sources_.end() ? nullptr : s->second->analysis;
}

ControllerCore::EditSnapshot ControllerCore::editSnapshot(const std::string& modId) const
{
    EditSnapshot out;
    std::lock_guard<std::mutex> lk(mu_);
    if (!model_.contains(modId))
        return out;
    const EditList& l = model_.editsFor(modId);
    out.revision = l.revision();
    out.canUndo = !l.ops().empty();
    out.canRedo = !l.redoOps().empty();
    const NoteEditStore store = NoteEditStore::fromEditList(l);
    for (const auto& e : store.edits())
        out.noteEdits.push_back(e.edit);
    return out;
}

bool ControllerCore::readOutputMono(const std::string& modId, int64_t start, int n, float* dst) const
{
    std::shared_ptr<ModHandle> h;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto m = mods_.find(modId);
        if (m == mods_.end())
            return false;
        h = m->second;
    }
    auto g = h->acquire();
    if (!g || !g->cache || n <= 0)
        return false;
    const int ch = std::min(g->cache->channels(), 2);
    float scratch[2][512];
    for (int off = 0; off < n; off += 512)
    {
        const int m = std::min(512, n - off);
        float* planes[2] = {scratch[0], scratch[1]};
        g->cache->read(start + off, planes, ch, m);
        for (int i = 0; i < m; ++i)
            dst[off + i] = ch == 2 ? 0.5f * (scratch[0][i] + scratch[1][i]) : scratch[0][i];
    }
    return true;
}

bool ControllerCore::renderPending(const std::string& modId) const
{
    std::shared_ptr<ModHandle> h;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto m = mods_.find(modId);
        if (m == mods_.end())
            return false;
        h = m->second;
    }
    auto g = h->acquire();
    return g && g->cache && g->cache->isPending(0, g->cache->length());
}

// silenced(m) = some open editor's scope contains m and a soloed modification, and m itself is not soloed.
// Recomputed from the registered scopes on every change, so closing an editor or shrinking its scope
// releases exactly what no other editor's solo still silences.
void ControllerCore::recomputeSilencedLocked()
{
    std::set<std::string> silenced;
    for (const auto& [session, scope] : mixScopes_)
    {
        bool any = false;
        for (const auto& id : scope)
            if (auto m = mods_.find(id); m != mods_.end())
                any = any || m->second->soloed();
        if (any)
            silenced.insert(scope.begin(), scope.end());
    }
    for (auto& [id, h] : mods_)
        h->silenced_.store(silenced.count(id) != 0 && !h->soloed());
}

uint64_t ControllerCore::openMixSession()
{
    std::lock_guard<std::mutex> lk(mu_);
    const uint64_t id = ++nextMixSession_;
    mixScopes_[id];
    return id;
}

void ControllerCore::setMixScope(uint64_t session, const std::vector<std::string>& scope)
{
    std::lock_guard<std::mutex> lk(mu_);
    if (auto it = mixScopes_.find(session); it != mixScopes_.end())
    {
        it->second = scope;
        recomputeSilencedLocked();
    }
}

void ControllerCore::closeMixSession(uint64_t session, const std::vector<std::string>& touched)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        mixScopes_.erase(session);
        for (const auto& id : touched)
            if (auto m = mods_.find(id); m != mods_.end())
            {
                m->second->muted_.store(false);
                m->second->solo_.store(false);
            }
        recomputeSilencedLocked();
    }
    for (const auto& id : touched)
        notifyMod(id);
}

void ControllerCore::setTrackMute(const std::string& modId, bool on)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto m = mods_.find(modId);
        if (m == mods_.end())
            return;
        m->second->muted_.store(on);
    }
    notifyMod(modId);
}

void ControllerCore::setTrackSolo(const std::string& modId, bool on)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto m = mods_.find(modId);
        if (m == mods_.end())
            return;
        m->second->solo_.store(on);
        recomputeSilencedLocked();
    }
    notifyMod(modId);
}

bool ControllerCore::trackMuted(const std::string& modId) const
{
    std::lock_guard<std::mutex> lk(mu_);
    auto m = mods_.find(modId);
    return m != mods_.end() && m->second->muted();
}

bool ControllerCore::trackSoloed(const std::string& modId) const
{
    std::lock_guard<std::mutex> lk(mu_);
    auto m = mods_.find(modId);
    return m != mods_.end() && m->second->soloed();
}

std::optional<SessionState> ControllerCore::snapshot() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return snapshotLocked({});
}

uint64_t ControllerCore::revision() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return model_.revision();
}

size_t ControllerCore::modificationCount() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return mods_.size();
}

std::optional<std::array<uint8_t, 16>> ControllerCore::sessionKey() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return sessionKey_;
}

void ControllerCore::setSessionKey(const std::array<uint8_t, 16>& key)
{
    std::lock_guard<std::mutex> lk(mu_);
    sessionKey_ = key;
    mirrorDirty_ = true;
}

void ControllerCore::setSessionBlob(std::vector<uint8_t> blob)
{
    std::lock_guard<std::mutex> lk(mu_);
    if (blob == sessionBlob_)
        return;
    sessionBlob_ = std::move(blob);
    mirrorDirty_ = true;
}

std::vector<uint8_t> ControllerCore::sessionBlob() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return sessionBlob_;
}

// ---------------------------------------------------------------------------------------------
// rendering

bool ControllerCore::waitForRender(const ModHandle& mod, int64_t s, int64_t e, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    bool analysisFailed = false;
    {
        std::unique_lock<std::mutex> lk(mu_);
        const auto ready = [&] {
            auto it = sources_.find(mod.sourceId());
            if (it == sources_.end())
                return true;
            const Source& src = *it->second;
            if (src.state == AnalysisState::Failed)
            {
                // Nothing will ever be rendered. A take with edits then bounces unedited: that is a failure,
                // not a ready block. Without edits the unprocessed audio is exactly right.
                analysisFailed = model_.contains(mod.id()) && !model_.editsFor(mod.id()).ops().empty();
                return true;
            }
            if (!src.audio) // nothing will arrive without sample access
                return !src.hasReader && !src.running && !src.queued;
            const bool hasEdits = model_.contains(mod.id()) && !model_.editsFor(mod.id()).ops().empty();
            return !hasEdits || src.analysis != nullptr;
        };
        if (!stateCv_.wait_until(lk, deadline, ready))
            return false;
    }
    if (analysisFailed)
        return false;
    auto g = mod.acquire(); // pins the render state across the wait
    if (!g || !g->scheduler)
        return true;
    const auto now = std::chrono::steady_clock::now();
    const auto left = deadline > now ? std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                                     : std::chrono::milliseconds(0);
    return g->scheduler->waitFor(s, e, left);
}

bool ControllerCore::waitForAnalysisIdle(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lk(mu_);
    return stateCv_.wait_for(lk, timeout, [&] { return queue_.empty() && activeJobs_ == 0; });
}
} // namespace hvda::plugin
