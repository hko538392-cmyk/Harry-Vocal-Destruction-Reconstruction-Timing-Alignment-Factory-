#include <hvda/plugin/VocalSync.h>

#include <hvda/engine/GrainEngine.h>
#include <hvda/plugin/CaptureReader.h>
#include <hvda/plugin/SourceAnalysis.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace hvda::plugin
{
namespace
{
using Interval = std::pair<int64_t, int64_t>;

std::string hexKey(const std::array<uint8_t, 16>& k)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (uint8_t b : k)
    {
        s += d[b >> 4];
        s += d[b & 15];
    }
    return s;
}

std::vector<Interval> intersect(const std::vector<Interval>& a, const std::vector<Interval>& b)
{
    std::vector<Interval> out;
    for (const auto& x : a)
        for (const auto& y : b)
        {
            const int64_t s = std::max(x.first, y.first), e = std::min(x.second, y.second);
            if (e > s)
                out.emplace_back(s, e);
        }
    std::sort(out.begin(), out.end());
    // merge touching / overlapping
    std::vector<Interval> merged;
    for (const auto& i : out)
        if (!merged.empty() && i.first <= merged.back().second)
            merged.back().second = std::max(merged.back().second, i.second);
        else
            merged.push_back(i);
    return merged;
}

std::string num(double v)
{
    char b[48];
    std::snprintf(b, sizeof b, "%.4g", v);
    return b;
}

const char* stateName(SyncState s)
{
    switch (s)
    {
    case SyncState::Running: return "running";
    case SyncState::Aligned:
    case SyncState::InTime: return "aligned";
    case SyncState::Failed: return "failed";
    case SyncState::Waiting:
    case SyncState::WaitingForLead: return "waiting";
    default: return "idle";
    }
}

constexpr uint8_t kSettingsMagic[4] = {'H', 'V', 'S', 'Y'};
} // namespace

std::string SyncStatus::line() const
{
    const std::string lead = leadName.empty() ? "the lead" : leadName;
    switch (state)
    {
    case SyncState::NothingCaptured: return "Nothing captured yet: play this track once";
    case SyncState::Analysing: return "Analysing this track...";
    case SyncState::NoPeers: return "Waiting for other vocals: put HVDA Editor for Logic on the other vocal tracks";
    case SyncState::WaitingForLead: return "Waiting for a lead: a track needs at least 2 s of voiced audio" + (detail.empty() ? std::string() : " (" + detail + ")");
    case SyncState::IsLead:
        return std::string(leadIsManual ? "This track is the lead (chosen by you)" : "This track is the lead (picked automatically)")
               + (otherPeers == 0 ? ". Waiting for other vocals" : "");
    case SyncState::Disabled: return "Align to lead is off";
    case SyncState::Waiting: return "Waiting to align to " + lead + (detail.empty() ? std::string() : ": " + detail);
    case SyncState::Running: return "Aligning to " + lead + "..." + (detail.empty() ? std::string() : " " + detail);
    case SyncState::Aligned: return "Aligned to " + lead + (detail.empty() ? std::string() : " (" + detail + ")");
    case SyncState::InTime: return "Already in time with " + lead;
    case SyncState::Failed: return "Could not align: " + detail;
    }
    return {};
}

AudioBuffer renderWarpedSpan(const AnalysedSource& an, const TimeMap& map, int64_t outStart, int64_t outEnd)
{
    AudioBuffer out;
    if (!an.audio || an.audio->frames() == 0 || outEnd <= outStart)
    {
        out.sampleRate = an.audio ? an.audio->sampleRate : 48000.0;
        out.channels = an.audio ? an.audio->channels : 1;
        out.data.assign(static_cast<size_t>(std::max(1, out.channels)), std::vector<float>(static_cast<size_t>(std::max<int64_t>(0, outEnd - outStart)), 0.0f));
        return out;
    }
    GrainEngine eng(an.audio->sampleRate);
    eng.process(*an.audio, an.marks, an.segments, PitchMap{}, map, out, outStart, outEnd);
    return out;
}

// ---------------------------------------------------------------------------------------------

/// "size@write-time" of a file, or "?" when it cannot be read. Changes whenever the file is appended to or rewritten.
static std::string fileStamp(const std::filesystem::path& p)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(p, ec);
    if (ec)
        return "?";
    const auto t = std::filesystem::last_write_time(p, ec);
    if (ec)
        return "?";
    return std::to_string(static_cast<unsigned long long>(size)) + "@" + std::to_string(static_cast<long long>(t.time_since_epoch().count()));
}

struct VocalSync::IntervalEst
{
    int64_t ta = 0, tb = 0; ///< timeline samples
    bool ok = false, inTime = false;
    std::string reason;
    bool transient = false;
    TimeMap full; ///< follower capture sample -> follower capture sample (lead timeline), unblended
    double p90ShiftMs = 0.0;
};

struct VocalSync::EstCache
{
    std::string sig;
    std::vector<IntervalEst> est;
};

struct VocalSync::Job
{
    uint64_t serial = 0;
    std::string estSig, renderSig;
    uint64_t editGen = 0;
    double tightness = 0.0, feel = 0.0;
    std::string leadKey, leadName;
    std::filesystem::path leadPath;
    double leadRate = 0.0;
    int64_t leadOrigin = 0;
    std::vector<Interval> leadRanges; ///< timeline
    AlignSource own;
};

VocalSync::VocalSync(CaptureEngine& engine, PeerRegistry& peers) : VocalSync(engine, peers, Config{}) {}

VocalSync::VocalSync(CaptureEngine& engine, PeerRegistry& peers, Config cfg) : engine_(engine), peers_(peers), cfg_(std::move(cfg))
{
    worker_ = std::thread([this] { workerLoop(); });
}

VocalSync::~VocalSync()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
        serial_.fetch_add(1); // cancels a running job
    }
    cv_.notify_all();
    if (worker_.joinable())
        worker_.join();
    engine_.publishAlignedLayer(nullptr);
}

double VocalSync::now() const
{
    if (cfg_.now)
        return cfg_.now();
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

void VocalSync::setSettings(const SyncSettings& s)
{
    std::lock_guard<std::mutex> lk(mu_);
    settings_ = s;
    settings_.tightness = std::clamp(settings_.tightness, 0.0, 1.0);
    settings_.feel = std::clamp(settings_.feel, 0.0, 1.0);
    bump();
}

SyncSettings VocalSync::settings() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return settings_;
}

void VocalSync::setTrackName(const std::string& name)
{
    std::lock_guard<std::mutex> lk(mu_);
    trackName_ = name;
}

void VocalSync::makeLead()
{
    const std::string key = hexKey(engine_.sessionKey());
    std::lock_guard<std::mutex> lk(mu_);
    settings_.choice = {true, key, now()};
    bump();
}

void VocalSync::setAuto()
{
    std::lock_guard<std::mutex> lk(mu_);
    settings_.choice = {false, "", now()};
    bump();
}

SyncStatus VocalSync::status() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return status_;
}

std::vector<uint8_t> VocalSync::encodeSettings() const
{
    SyncSettings s = settings();
    std::vector<uint8_t> b(kSettingsMagic, kSettingsMagic + 4);
    b.push_back(1); // version
    b.push_back(s.enabled ? 1 : 0);
    const auto putF = [&](double v) {
        const float f = static_cast<float>(v);
        uint8_t t[4];
        std::memcpy(t, &f, 4);
        b.insert(b.end(), t, t + 4);
    };
    putF(s.tightness);
    putF(s.feel);
    b.push_back(s.choice.manual ? 1 : 0);
    const uint16_t kl = static_cast<uint16_t>(std::min<size_t>(s.choice.key.size(), 64));
    b.push_back(static_cast<uint8_t>(kl & 255));
    b.push_back(static_cast<uint8_t>(kl >> 8));
    b.insert(b.end(), s.choice.key.begin(), s.choice.key.begin() + kl);
    uint8_t t[8];
    std::memcpy(t, &s.choice.at, 8);
    b.insert(b.end(), t, t + 8);
    return b;
}

bool VocalSync::restoreSettings(const uint8_t* d, size_t n)
{
    if (d == nullptr || n < 4 + 1 + 1 + 8 + 1 + 2 + 8 || std::memcmp(d, kSettingsMagic, 4) != 0 || d[4] != 1)
        return false;
    SyncSettings s;
    size_t o = 5;
    s.enabled = d[o++] != 0;
    const auto getF = [&]() {
        float f;
        std::memcpy(&f, d + o, 4);
        o += 4;
        return static_cast<double>(f);
    };
    s.tightness = getF();
    s.feel = getF();
    if (!(s.tightness >= 0.0 && s.tightness <= 1.0 && s.feel >= 0.0 && s.feel <= 1.0))
        return false;
    s.choice.manual = d[o++] != 0;
    const size_t kl = static_cast<size_t>(d[o]) | (static_cast<size_t>(d[o + 1]) << 8);
    o += 2;
    if (kl > 64 || o + kl + 8 > n)
        return false;
    s.choice.key.assign(reinterpret_cast<const char*>(d + o), kl);
    o += kl;
    std::memcpy(&s.choice.at, d + o, 8);
    if (!std::isfinite(s.choice.at) || s.choice.at < 0.0)
        s.choice.at = 0.0;
    setSettings(s);
    return true;
}

// ---------------------------------------------------------------------------------------------
// message thread

void VocalSync::tick()
{
    const AlignSource src = engine_.alignSource();
    const bool captured = engine_.status().captured;
    const PeerSnapshot snap = peers_.snapshot();
    const std::string selfKey = hexKey(engine_.sessionKey());

    std::lock_guard<std::mutex> lk(mu_);
    const double t = now();

    // this track's stats (worker)
    if (src.analysis && statsRequested_ != src.analysis.get())
    {
        statsRequested_ = src.analysis.get();
        statsFor_ = src.analysis;
        statsSpans_ = src.spans;
        statsWanted_ = true;
        cv_.notify_all();
    }
    const bool haveStatsNow = src.analysis && haveStats_ && statsKey_ == src.analysis.get();

    // election inputs: self first, then the other instances that published a track key
    std::vector<LeadInput> inputs;
    std::map<std::string, const PeerEntry*> byKey;
    {
        LeadInput me;
        me.key = selfKey;
        me.hasCapture = !src.spans.empty();
        me.hasStats = haveStatsNow;
        me.stats = selfStats_;
        me.believedLead = believed_;
        me.choice = settings_.choice;
        inputs.push_back(me);
    }
    for (const PeerEntry& e : snap.entries)
    {
        if (e.isSelf || e.rec.trackKey.empty() || e.rec.trackKey == selfKey || byKey.count(e.rec.trackKey) != 0)
            continue;
        byKey[e.rec.trackKey] = &e;
        LeadInput p;
        p.key = e.rec.trackKey;
        p.hasCapture = e.hasCapture;
        p.hasStats = e.rec.hasStats;
        p.stats = e.rec.stats;
        p.believedLead = e.rec.believedLead;
        p.choice = e.rec.choice;
        inputs.push_back(p);
    }
    const LeadDecision dec = electLead(inputs);
    believed_ = dec.key;

    SyncStatus st;
    st.otherPeers = static_cast<int>(inputs.size()) - 1;
    st.leadKey = dec.key;
    st.leadIsManual = dec.why == LeadDecision::Why::Manual;
    const auto nameOf = [&](const std::string& key) -> std::string {
        if (key == selfKey)
            return trackName_.empty() ? std::string("This track") : trackName_;
        const auto it = byKey.find(key);
        if (it != byKey.end() && !it->second->rec.trackName.empty())
            return it->second->rec.trackName;
        return "Track " + key.substr(0, 4);
    };
    st.leadName = dec.key.empty() ? std::string() : nameOf(dec.key);
    for (const LeadInput& in : inputs)
    {
        SyncPeer sp;
        sp.key = in.key;
        sp.name = nameOf(in.key);
        sp.isSelf = in.key == selfKey;
        sp.isLead = in.key == dec.key;
        sp.score = in.hasStats ? scoreStats(in.stats) : 0.0;
        st.peers.push_back(sp);
    }

    // is a layer worth having, and what would it be built from?
    bool want = false;
    std::string estSig, renderSig;
    std::vector<Interval> overlap;
    const PeerEntry* leadEntry = nullptr;
    if (!src.analysis)
        st.state = captured ? SyncState::Analysing : SyncState::NothingCaptured;
    else if (!haveStatsNow)
        st.state = SyncState::Analysing;
    else if (st.otherPeers == 0 && !(settings_.choice.manual && settings_.choice.key == selfKey))
        st.state = SyncState::NoPeers; // alone: nobody to lead or follow (unless the user already made this track the lead)
    else if (dec.key.empty())
    {
        st.state = SyncState::WaitingForLead;
        const auto sw = std::count_if(inputs.begin(), inputs.end(), [](const LeadInput& i) { return i.hasCapture && !i.hasStats; });
        if (sw > 0)
            st.detail = "some tracks are still being analysed";
    }
    else if (dec.key == selfKey)
        st.state = SyncState::IsLead;
    else if (!settings_.enabled)
        st.state = SyncState::Disabled;
    else
    {
        const auto it = byKey.find(dec.key);
        leadEntry = it != byKey.end() ? it->second : nullptr;
        if (leadEntry == nullptr || !leadEntry->hasCapture || leadEntry->rec.capturePath.empty())
        {
            st.state = SyncState::Waiting;
            st.detail = "the lead has nothing captured yet";
        }
        else
        {
            std::vector<Interval> own;
            for (const auto& s : src.spans)
                own.emplace_back(s.first + src.origin, s.second + src.origin);
            overlap = intersect(own, leadEntry->rec.ranges);
            const int64_t minLen = static_cast<int64_t>(cfg_.sync.minOverlapSec * std::max(1.0, src.sampleRate));
            overlap.erase(std::remove_if(overlap.begin(), overlap.end(), [&](const Interval& i) { return i.second - i.first < minLen; }), overlap.end());
            if (overlap.empty())
            {
                st.state = SyncState::Waiting;
                st.detail = "play this track and the lead over the same section (at least " + num(cfg_.sync.minOverlapSec) + " s)";
            }
            else
            {
                want = true;
                // Everything the estimate is computed from: the lead's capture (path, and size + write time so a
                // rewritten take over the same ranges is noticed), where it sits on the timeline, and this
                // track's own analysed audio. Tightness / Feel / edits are deliberately not part of it.
                char c[160];
                std::snprintf(c, sizeof c, "|%lld|%.1f|%p|", static_cast<long long>(leadEntry->rec.origin), leadEntry->rec.sampleRate,
                              static_cast<const void*>(src.analysis.get()));
                estSig = dec.key + "|" + leadEntry->rec.capturePath + c + fileStamp(leadEntry->rec.capturePath);
                for (const auto& i : overlap)
                    estSig += "|" + std::to_string(i.first) + "-" + std::to_string(i.second);
                char b[96];
                std::snprintf(b, sizeof b, "|%llu|%p|%.4f|%.4f", static_cast<unsigned long long>(src.editGeneration),
                              static_cast<const void*>(src.analysis.get()), settings_.tightness, settings_.feel);
                renderSig = estSig + b;
            }
        }
    }

    if (!want)
    {
        if (engine_.alignedLayer())
            engine_.publishAlignedLayer(nullptr);
        if (!requestedSig_.empty() || busy_)
            serial_.fetch_add(1); // cancels a running job: nothing to align to any more
        requestedSig_.clear();
        wantSig_.clear();
        outcome_ = Outcome{};
    }
    else
    {
        if (renderSig != wantSig_)
        {
            // only Tightness / Feel moved (same estimate, edits and analysis): settle faster
            const bool sameBase = !wantSig_.empty() && wantSig_.substr(0, wantSig_.rfind('|', wantSig_.rfind('|') - 1)) ==
                                                           renderSig.substr(0, renderSig.rfind('|', renderSig.rfind('|') - 1));
            wantSig_ = renderSig;
            wantSince_ = t - (sameBase ? cfg_.settleSeconds - cfg_.fastSettleSeconds : 0.0);
        }
        if (renderSig != requestedSig_ && t - wantSince_ >= cfg_.settleSeconds && !(retryAt_ > t))
        {
            auto job = std::make_unique<Job>();
            job->serial = serial_.fetch_add(1) + 1;
            job->estSig = estSig;
            job->renderSig = renderSig;
            job->editGen = src.editGeneration;
            job->tightness = settings_.tightness;
            job->feel = settings_.feel;
            job->leadKey = dec.key;
            job->leadName = st.leadName;
            job->leadPath = leadEntry->rec.capturePath;
            job->leadRate = leadEntry->rec.sampleRate;
            job->leadOrigin = leadEntry->rec.origin;
            job->leadRanges = leadEntry->rec.ranges;
            job->own = src;
            job_ = std::move(job);
            requestedSig_ = renderSig;
            outcome_ = Outcome{};
            outcome_.sig = renderSig;
            outcome_.state = SyncState::Running;
            cv_.notify_all();
        }
        // a transient failure is retried after a while
        if (outcome_.sig == requestedSig_ && outcome_.state == SyncState::Failed && outcome_.retryable && !busy_ && retryAt_ == 0.0)
            retryAt_ = t + cfg_.retrySeconds;
        if (retryAt_ > 0.0 && t >= retryAt_)
        {
            retryAt_ = 0.0;
            requestedSig_.clear();
        }
        const bool mine = outcome_.sig == renderSig;
        if (mine && outcome_.state == SyncState::Failed)
        {
            st.state = SyncState::Failed;
            st.detail = outcome_.detail;
        }
        else if (mine && !busy_ && !job_ && (outcome_.state == SyncState::Aligned || outcome_.state == SyncState::InTime))
        {
            st.state = outcome_.state;
            st.detail = outcome_.detail;
            st.p90ShiftMs = outcome_.p90;
        }
        else if (mine || renderSig == requestedSig_)
        {
            st.state = SyncState::Running;
            st.detail = outcome_.detail;
        }
        else
        {
            st.state = SyncState::Waiting;
            st.detail = "settling";
        }
    }

    // publish this instance's sync fields
    SyncPublish pub;
    pub.trackKey = selfKey;
    pub.origin = src.origin;
    pub.hasStats = haveStatsNow;
    pub.stats = selfStats_;
    pub.believedLead = believed_;
    pub.choice = settings_.choice;
    pub.alignState = stateName(st.state);
    pub.alignDetail = st.line();
    peers_.setSync(pub);

    const bool changed = st.state != status_.state || st.detail != status_.detail || st.leadKey != status_.leadKey
        || st.leadName != status_.leadName || st.otherPeers != status_.otherPeers || st.leadIsManual != status_.leadIsManual
        || st.peers.size() != status_.peers.size();
    status_ = std::move(st);
    if (changed)
        bump();
}

bool VocalSync::waitUntilIdle(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        tick();
        {
            std::lock_guard<std::mutex> lk(mu_);
            const bool pendingWork = busy_ || job_ || statsWanted_ || (!wantSig_.empty() && wantSig_ != requestedSig_);
            const SyncState s = status_.state;
            if (!pendingWork && s != SyncState::Running && s != SyncState::Analysing)
                return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// worker

void VocalSync::workerLoop()
{
    EstCache cache;
    for (;;)
    {
        std::unique_ptr<Job> job;
        std::shared_ptr<const AnalysedSource> statsAn;
        std::vector<Interval> statsSpans;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return stop_ || statsWanted_ || job_; });
            if (stop_)
                return;
            if (statsWanted_)
            {
                statsAn = std::move(statsFor_);
                statsSpans = std::move(statsSpans_);
                statsWanted_ = false;
                busy_ = true;
            }
            else
            {
                job = std::move(job_);
                busy_ = true;
            }
        }
        if (statsAn)
            computeStats(statsAn, statsSpans);
        if (job)
            runAlign(*job, cache);
        std::lock_guard<std::mutex> lk(mu_);
        busy_ = false;
        bump();
    }
}

void VocalSync::computeStats(const std::shared_ptr<const AnalysedSource>& an, const std::vector<Interval>& spans)
{
    VocalStats st;
    if (an && an->audio && !an->audio->data.empty())
    {
        const AudioBuffer& a = *an->audio;
        const size_t n = a.frames();
        std::vector<float> mix;
        const float* mono = nullptr;
        if (a.data.size() == 1)
            mono = a.data[0].data();
        else
        {
            mix.assign(n, 0.0f);
            const float g = 1.0f / static_cast<float>(a.data.size());
            for (const auto& ch : a.data)
                for (size_t i = 0; i < n && i < ch.size(); ++i)
                    mix[i] += ch[i] * g;
            mono = mix.data();
        }
        st = computeVocalStats(mono, n, a.sampleRate, spans, an->segments);
    }
    std::lock_guard<std::mutex> lk(mu_);
    statsKey_ = an.get();
    statsHold_ = an;
    selfStats_ = st;
    haveStats_ = true;
}

void VocalSync::runAlign(const Job& job, EstCache& cache)
{
    const auto cancelled = [&] { return serial_.load() != job.serial; };
    const auto finish = [&](SyncState state, const std::string& detail, double p90, bool retryable, bool published) {
        std::lock_guard<std::mutex> lk(mu_);
        if (cancelled())
            return;
        outcome_.sig = job.renderSig;
        outcome_.state = state;
        outcome_.detail = detail;
        outcome_.p90 = p90;
        outcome_.retryable = retryable;
        outcome_.builtEditGen = job.editGen;
        outcome_.builtFor = job.own.analysis.get();
        outcome_.layerPublished = published;
    };
    const AlignSource& own = job.own;
    if (!own.analysis || !own.analysis->audio)
    {
        finish(SyncState::Failed, "this track's capture is not ready", 0.0, true, false);
        return;
    }
    const double sr = own.sampleRate;
    if (!(sr > 0.0) || std::fabs(job.leadRate - sr) > 0.5)
    {
        finish(SyncState::Failed, "the lead was captured at " + num(job.leadRate) + " Hz and this track at " + num(sr) + " Hz", 0.0, false, false);
        return;
    }
    const AudioBuffer& audio = *own.analysis->audio;
    const int64_t ownFrames = static_cast<int64_t>(audio.frames());
    std::vector<Interval> ownTl;
    for (const auto& s : own.spans)
        ownTl.emplace_back(s.first + own.origin, s.second + own.origin);
    std::vector<Interval> overlap = intersect(ownTl, job.leadRanges);
    const int64_t minLen = static_cast<int64_t>(cfg_.sync.minOverlapSec * sr);
    overlap.erase(std::remove_if(overlap.begin(), overlap.end(), [&](const Interval& i) { return i.second - i.first < minLen; }), overlap.end());
    if (overlap.empty())
    {
        finish(SyncState::Failed, "no overlapping audio with the lead yet", 0.0, false, false);
        return;
    }

    // 1. estimate (cached across Tightness / Feel / edit changes)
    if (cache.sig != job.estSig)
    {
        cache.sig = job.estSig;
        cache.est.clear();
        const int64_t pad = static_cast<int64_t>(1.0 * sr);
        for (const Interval& iv : overlap)
        {
            if (cancelled())
                return;
            IntervalEst e;
            e.ta = iv.first;
            e.tb = iv.second;
            const int64_t w0 = std::max({iv.first - pad, own.origin, job.leadOrigin});
            const int64_t w1 = std::min({iv.second + pad, own.origin + ownFrames});
            if (w1 - w0 < minLen)
            {
                e.reason = "too little overlapping audio";
                cache.est.push_back(e);
                continue;
            }
            if (static_cast<double>(w1 - w0) > cfg_.maxWindowSec * sr)
            {
                e.reason = "the overlap with the lead is too long to align at once (over " + num(std::round(cfg_.maxWindowSec / 60.0)) + " minutes)";
                cache.est.push_back(e);
                continue;
            }
            std::vector<float> leadMono;
            const CaptureRead rr = readCaptureMono(job.leadPath, w0 - job.leadOrigin, w1 - w0, leadMono, cfg_.capturesRoot);
            if (!rr.ok)
            {
                e.reason = "could not read the lead's capture: " + rr.error;
                e.transient = true;
                cache.est.push_back(e);
                continue;
            }
            const int64_t c0 = w0 - own.origin;
            std::vector<float> folMono(static_cast<size_t>(w1 - w0), 0.0f);
            const float g = 1.0f / static_cast<float>(std::max<size_t>(1, audio.data.size()));
            for (const auto& ch : audio.data)
                for (int64_t i = 0; i < w1 - w0 && c0 + i < ownFrames; ++i)
                    folMono[static_cast<size_t>(i)] += ch[static_cast<size_t>(c0 + i)] * g;
            const SyncResult sres = alignToLead(leadMono.data(), leadMono.size(), folMono.data(), folMono.size(), sr, cfg_.sync);
            e.ok = sres.ok;
            e.reason = sres.reason;
            e.inTime = sres.alreadyInTime;
            e.p90ShiftMs = sres.p90ShiftMs;
            if (sres.ok && !sres.alreadyInTime)
                for (const auto& k : sres.map.srcToOut)
                    e.full.srcToOut.emplace_back(k.first + c0, k.second + c0); // window -> follower capture coordinates
            cache.est.push_back(std::move(e));
        }
    }
    if (cancelled())
        return;

    // 2. render the aligned pieces from the follower's current edited render
    auto layer = std::make_shared<AlignedLayer>();
    layer->sourceKey = own.analysis->audio;
    layer->editGeneration = job.editGen;
    int aligned = 0, inTime = 0, failed = 0;
    double p90 = 0.0;
    std::string firstReason;
    bool transient = false;
    for (const IntervalEst& e : cache.est)
    {
        if (!e.ok)
        {
            ++failed;
            if (firstReason.empty())
            {
                firstReason = e.reason;
                transient = e.transient;
            }
            continue;
        }
        if (e.inTime)
        {
            ++inTime;
            continue;
        }
        if (cancelled())
            return;
        if (own.hasEdits)
        {
            // wait for the render of the edits (the aligned audio is built from it)
            const auto deadline = std::chrono::steady_clock::now() + cfg_.renderWait;
            while (engine_.core().renderPending(CaptureEngine::kModId) && std::chrono::steady_clock::now() < deadline && !cancelled())
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (cancelled())
                return;
        }
        const int64_t a = e.ta - own.origin, b = e.tb - own.origin;
        const int64_t pad2 = static_cast<int64_t>(0.5 * sr);
        const int64_t r0 = std::max<int64_t>(0, a - pad2), r1 = std::min<int64_t>(ownFrames, b + pad2);
        auto win = std::make_shared<AudioBuffer>();
        win->sampleRate = sr;
        win->channels = audio.channels;
        if (own.hasEdits)
        {
            if (!engine_.readEditedRender(r0, r1 - r0, static_cast<int>(audio.data.size()), win->data))
            {
                finish(SyncState::Failed, "the edited audio is not ready", 0.0, true, false);
                return;
            }
        }
        else
            for (const auto& ch : audio.data)
                win->data.emplace_back(ch.begin() + r0, ch.begin() + r1);
        auto an = analyseSource(win, ContentHash{}, [&](float) { return !cancelled(); });
        if (!an)
            return; // cancelled
        TimeMap local = blendWarp(e.full, job.tightness, job.feel, sr);
        {
            // Where the follower has audio on both sides of a section edge, the aligned copy is crossfaded with
            // the unaligned one there: bring the shift to nothing so the two copies coincide. The start or end
            // of the follower's own audio has nothing beside it and keeps its shift.
            bool audioBeforeStart = false, audioAfterEnd = false;
            for (const auto& sp : own.spans)
            {
                audioBeforeStart = audioBeforeStart || (sp.first < a && sp.second > a);
                audioAfterEnd = audioAfterEnd || (sp.first < b && sp.second > b);
            }
            local = taperEnds(local, a, b, sr, audioBeforeStart, audioAfterEnd, cfg_.edgeTaperSec);
        }
        for (auto& k : local.srcToOut)
        {
            k.first -= r0;
            k.second -= r0;
        }
        AudioBuffer out = renderWarpedSpan(*an, local, a - r0, b - r0);
        AlignedLayer::Piece piece;
        piece.start = a;
        piece.end = b;
        piece.data = std::move(out.data);
        for (auto& ch : piece.data)
            ch.resize(static_cast<size_t>(b - a), 0.0f);
        layer->pieces.push_back(std::move(piece));
        ++aligned;
        p90 = std::max(p90, e.p90ShiftMs * job.tightness);
    }
    if (cancelled())
        return;

    if (aligned > 0)
    {
        // valid only if the capture and its edits are still what we built from
        const AlignSource now2 = engine_.alignSource();
        if (now2.editGeneration != job.editGen || now2.analysis.get() != own.analysis.get())
        {
            finish(SyncState::Failed, "the track changed while aligning", 0.0, true, false);
            return;
        }
        std::sort(layer->pieces.begin(), layer->pieces.end(), [](const AlignedLayer::Piece& x, const AlignedLayer::Piece& y) { return x.start < y.start; });
        engine_.publishAlignedLayer(layer);
        std::string detail = "moved by up to " + num(std::round(p90)) + " ms";
        if (failed > 0 || inTime > 0)
            detail += "; " + std::to_string(aligned) + " of " + std::to_string(aligned + inTime + failed) + " overlapping sections";
        finish(SyncState::Aligned, detail, p90, false, true);
    }
    else
    {
        engine_.publishAlignedLayer(nullptr);
        if (failed == 0 && inTime > 0)
            finish(SyncState::InTime, "", 0.0, false, false);
        else
            finish(SyncState::Failed, firstReason.empty() ? "no usable overlap with the lead" : firstReason, 0.0, transient, false);
    }
}

std::vector<uint8_t> wrapPluginState(const std::vector<uint8_t>& engine, const std::vector<uint8_t>& sync)
{
    std::vector<uint8_t> b = {'H', 'V', 'D', 'P', 1};
    const auto putU32 = [&](size_t v) {
        for (int i = 0; i < 4; ++i)
            b.push_back(static_cast<uint8_t>((v >> (8 * i)) & 255));
    };
    b.reserve(5 + 8 + engine.size() + sync.size());
    putU32(engine.size());
    b.insert(b.end(), engine.begin(), engine.end());
    putU32(sync.size());
    b.insert(b.end(), sync.begin(), sync.end());
    return b;
}

UnwrappedState unwrapPluginState(const uint8_t* d, size_t n)
{
    UnwrappedState u;
    if (d == nullptr || n == 0)
        return u;
    if (n < 4 || std::memcmp(d, "HVDP", 4) != 0)
    {
        u.ok = true; // legacy: the whole blob is the engine's
        u.engine = d;
        u.engineSize = n;
        return u;
    }
    const auto getU32 = [&](size_t o) {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i)
            v |= static_cast<uint32_t>(d[o + static_cast<size_t>(i)]) << (8 * i);
        return static_cast<size_t>(v);
    };
    if (n < 5 + 4 || d[4] != 1)
        return u;
    size_t o = 5;
    const size_t es = getU32(o);
    o += 4;
    if (es > n - o || n - o - es < 4)
        return u;
    u.engine = d + o;
    u.engineSize = es;
    o += es;
    const size_t ss = getU32(o);
    o += 4;
    if (ss > n - o)
        return u;
    u.sync = d + o;
    u.syncSize = ss;
    u.ok = true;
    return u;
}
} // namespace hvda::plugin
