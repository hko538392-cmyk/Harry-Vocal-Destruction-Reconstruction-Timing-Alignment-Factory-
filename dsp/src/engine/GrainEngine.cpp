#include <hvda/engine/GrainEngine.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace hvda
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

constexpr double kCrossfadeSec = 0.005;          ///< equal-power crossfade at shiftable/rigid joins
constexpr double kIsolatedCreakReachSec = 0.300; ///< ruling: isolated creak follows a note this close
constexpr double kGapFactor = 1.6;               ///< mark interval > this x local period = missed mark
constexpr double kNormFloor = 0.5;               ///< window-sum normalisation floor
constexpr double kMinVoicedOutFraction = 0.25;   ///< most a shiftable region can be compressed
constexpr double kFallbackPeriodSec = 0.005;     ///< grain grid for a region with < 2 marks
constexpr int kEdgePeriods = 2;                  ///< virtual marks past each region edge
/// Grain window half-lengths in mark intervals: 1.25 = 2.5-period grains (task 6.6). Two-period grains
/// copy each repeated/dropped period whole (the "mechanical" PSOLA repetition on real voices); three
/// periods smear the glottal pulse and colour the long-term spectrum (dips to -6 dB at +200 c).
constexpr double kGrainHalfScale = 1.25;
constexpr int kSincHalf = 8;                     ///< fractional read: 16-tap Kaiser-windowed sinc
constexpr double kKaiserBeta = 8.0;
constexpr double kLfBinSec = 0.001;   ///< local-mean bins (triangle-averaged, ~1 kHz rate)
constexpr int kLfHalfTaps = 200;      ///< +/- 200 bins (~200 ms) zero-phase lowpass
constexpr double kLfCutoffHz = 35.0;  ///< local mean = everything below ~35 Hz (DC, rumble)
constexpr double kLevelKernelHalfSec = 0.0125; ///< level-match gain smoothing: Hann, +/- 12.5 ms
constexpr double kLevelMinGain = 0.25;         ///< level-match clamp: +/- 12 dB
constexpr double kLevelMaxGain = 4.0;
constexpr double kLevelEps = 1e-10;            ///< mean-square floor: silence reads as gain 1

bool isShiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

double besselI0(double x)
{
    double sum = 1.0, term = 1.0;
    const double q = x * x / 4.0;
    for (int k = 1; k < 64; ++k)
    {
        term *= q / (static_cast<double>(k) * k);
        sum += term;
        if (term < sum * 1e-17)
            break;
    }
    return sum;
}

int64_t floorDiv(int64_t a, int64_t b)
{
    const int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

/// One output region: a rigid copy or a PSOLA-rendered (shiftable) stretch of the source.
struct Region
{
    int64_t a = 0, b = 0; ///< source [a, b)
    bool shift = false;
    /// Creak spans (attached or isolated) shifted with their note: constant cents taken from the
    /// nearest Voiced segment's edge, instead of the PitchMap at their own time.
    struct Override
    {
        int64_t a, b;
        double cents;
    };
    std::vector<Override> overrides;
    int64_t B0 = 0, B1 = 0; ///< output [B0, B1)
    // Internal map of a shiftable region: out(s) = B0 + (time.outAtExact(s) - Qa) * scale.
    double Qa = 0.0, scale = 1.0;
    bool useMap = true;

    int64_t rigidOffset() const { return B0 - a; } ///< rigid: out = src + offset
};

struct Layout
{
    std::vector<Region> regions;
    int64_t length = 0;
};

class Planner
{
public:
    Planner(double sr, int64_t n, const std::vector<Segment>& segs, const PitchMap& pitch, const TimeMap& time)
        : sr_(sr), pitch_(pitch), time_(time)
    {
        // Clip to [0, n) and fill holes with Silence (rigid).
        int64_t pos = 0;
        for (const auto& s : segs)
        {
            const int64_t a = std::max(pos, std::max<int64_t>(0, s.start));
            const int64_t b = std::min(n, s.end);
            if (b <= a)
                continue;
            if (a > pos)
                segs_.push_back({pos, a, SegmentClass::Silence, 0.f});
            segs_.push_back({a, b, s.cls, s.confidence});
            pos = b;
        }
        if (pos < n)
            segs_.push_back({pos, n, SegmentClass::Silence, 0.f});
    }

    Layout plan() const
    {
        enum class Kind
        {
            Rigid,
            Shift,
            Candidate ///< zero pitch + integer translation: rigid iff it lands at its own offset
        };
        struct Piece
        {
            int64_t a, b;
            Kind kind;
            int64_t off;       ///< Candidate: its translation offset
            bool override;     ///< Creak with its note's constant cents
            double cents;
        };
        std::vector<Piece> pieces;
        size_t i = 0;
        while (i < segs_.size())
        {
            if (!isShiftable(segs_[i].cls))
            {
                pieces.push_back({segs_[i].start, segs_[i].end, Kind::Rigid, 0, false, 0.0});
                ++i;
                continue;
            }
            size_t j = i;
            bool hasVoiced = false;
            while (j < segs_.size() && isShiftable(segs_[j].cls))
                hasVoiced |= segs_[j++].cls == SegmentClass::Voiced;
            for (size_t k = i; k < j; ++k)
            {
                const auto& s = segs_[k];
                // Creak (attached or isolated) takes the nearest Voiced edge's cents within 300 ms;
                // an isolated run with no voiced segment that close stays rigid.
                bool override = false;
                double cents = 0.0;
                if (s.cls == SegmentClass::Creak)
                {
                    override = nearestVoicedCents(s.start, s.end, cents);
                    if (!override && !hasVoiced)
                    {
                        pieces.push_back({s.start, s.end, Kind::Rigid, 0, false, 0.0});
                        continue;
                    }
                }
                const bool zeroPitch = override ? cents == 0.0 : pitchZero(s.start, s.end);
                int64_t off = 0;
                const bool cand = zeroPitch && timeTranslation(s.start, s.end, off);
                pieces.push_back({s.start, s.end, cand ? Kind::Candidate : Kind::Shift, off, override, cents});
            }
            i = j;
        }

        // Placement. A rigid region lands where its predecessor ends: at outAt(start) after a shiftable
        // region (which ends at outAt(its end)), else contiguous with the rigid run it extends. A
        // Candidate is copied bit for bit only if it would land exactly at its own translation offset;
        // otherwise it stays shiftable so it absorbs the TimeMap change (a 0 c and a +1 c edit then
        // produce the same timeline).
        Layout L;
        const auto shiftEnd = [&](const Region& r, int64_t srcEnd) {
            const auto minLen = std::max<int64_t>(
                1, static_cast<int64_t>(kMinVoicedOutFraction * static_cast<double>(srcEnd - r.a)));
            return std::max(std::llround(time_.outAtExact(static_cast<double>(srcEnd))), r.B0 + minLen);
        };
        const auto finalize = [&](Region& r, int64_t B1) {
            r.B1 = B1;
            if (!r.shift)
                return;
            r.Qa = time_.outAtExact(static_cast<double>(r.a));
            const double Qb = time_.outAtExact(static_cast<double>(r.b));
            if (Qb > r.Qa)
                r.scale = static_cast<double>(B1 - r.B0) / (Qb - r.Qa);
            else
            {
                r.useMap = false;
                r.scale = static_cast<double>(B1 - r.B0) / static_cast<double>(r.b - r.a);
            }
        };
        for (const auto& p : pieces)
        {
            int64_t Bnext;
            if (L.regions.empty())
                Bnext = std::llround(time_.outAtExact(static_cast<double>(p.a)));
            else if (L.regions.back().shift)
                Bnext = shiftEnd(L.regions.back(), p.a);
            else
                Bnext = L.regions.back().B0 + (p.a - L.regions.back().a);
            const bool shift = p.kind == Kind::Shift || (p.kind == Kind::Candidate && Bnext - p.a != p.off);
            if (!L.regions.empty() && L.regions.back().shift == shift)
            {
                auto& r = L.regions.back();
                r.b = p.b;
                if (shift && p.override)
                    r.overrides.push_back({p.a, p.b, p.cents});
                continue;
            }
            if (!L.regions.empty())
                finalize(L.regions.back(), Bnext);
            Region r;
            r.a = p.a;
            r.b = p.b;
            r.shift = shift;
            r.B0 = Bnext;
            if (shift && p.override)
                r.overrides.push_back({p.a, p.b, p.cents});
            L.regions.push_back(r);
        }
        if (L.regions.empty())
            return L;
        auto& last = L.regions.back();
        finalize(last, last.shift ? shiftEnd(last, last.b) : last.B0 + (last.b - last.a));
        L.length = last.B1;
        return L;
    }

    const std::vector<Segment>& segments() const { return segs_; }

private:
    bool pitchZero(int64_t a, int64_t b) const
    {
        if (pitch_.centsAt(a) != 0.f || pitch_.centsAt(b - 1) != 0.f)
            return false;
        for (const auto& k : pitch_.cents)
            if (k.first >= a && k.first < b && k.second != 0.f)
                return false;
        return true;
    }

    /// TimeMap is a pure integer translation across [a, b].
    bool timeTranslation(int64_t a, int64_t b, int64_t& offOut) const
    {
        const double off = time_.outAtExact(static_cast<double>(a)) - static_cast<double>(a);
        if (off != std::floor(off) || time_.outAtExact(static_cast<double>(b)) - static_cast<double>(b) != off)
            return false;
        for (const auto& k : time_.srcToOut)
            if (k.first > a && k.first < b && static_cast<double>(k.second - k.first) != off)
                return false;
        offOut = static_cast<int64_t>(off);
        return true;
    }

    /// Ruling: Creak takes the PitchMap value at the nearest point of the nearest Voiced segment within
    /// 300 ms (edge to edge, so an adjacent note wins at distance 0; ties prefer the earlier one).
    bool nearestVoicedCents(int64_t a, int64_t b, double& cents) const
    {
        const auto reach = static_cast<int64_t>(std::llround(kIsolatedCreakReachSec * sr_));
        int64_t best = reach + 1, point = 0;
        for (const auto& s : segs_)
        {
            if (s.cls != SegmentClass::Voiced)
                continue;
            int64_t d, p;
            if (s.end <= a)
                d = a - s.end, p = s.end - 1;
            else if (s.start >= b)
                d = s.start - b, p = s.start;
            else
                continue;
            if (d < best)
                best = d, point = p;
        }
        if (best > reach)
            return false;
        cents = static_cast<double>(pitch_.centsAt(point));
        return true;
    }

    double sr_;
    const PitchMap& pitch_;
    const TimeMap& time_;
    std::vector<Segment> segs_;
};

/// Source-to-output map inside a shiftable region (slope-1 outside it).
double outOf(const Region& r, const TimeMap& time, double s)
{
    if (s < static_cast<double>(r.a))
        return static_cast<double>(r.B0) + (s - static_cast<double>(r.a));
    if (s > static_cast<double>(r.b))
        return static_cast<double>(r.B1) + (s - static_cast<double>(r.b));
    if (r.useMap)
        return static_cast<double>(r.B0) + (time.outAtExact(s) - r.Qa) * r.scale;
    return static_cast<double>(r.B0) + (s - static_cast<double>(r.a)) * r.scale;
}

double srcOf(const Region& r, const TimeMap& time, double t)
{
    if (t < static_cast<double>(r.B0))
        return static_cast<double>(r.a) + (t - static_cast<double>(r.B0));
    if (t > static_cast<double>(r.B1))
        return static_cast<double>(r.b) + (t - static_cast<double>(r.B1));
    if (r.useMap)
        return time.srcAtExact(r.Qa + (t - static_cast<double>(r.B0)) / r.scale);
    return static_cast<double>(r.a) + (t - static_cast<double>(r.B0)) / r.scale;
}

/// Local mean (< kLfCutoffHz) of one channel: triangle-averaged bins on a global grid (bin j centred on
/// source sample j * bin), a zero-phase windowed-sinc lowpass over bins, linear interpolation between
/// bins. Every value depends only on fixed source samples in a fixed order (sub-range determinism).
class LocalMean
{
public:
    LocalMean(const std::vector<float>& x, int64_t bin, const std::vector<double>& taps, double lo, double hi)
        : x_(x), bin_(bin)
    {
        const int half = static_cast<int>(taps.size() / 2);
        j0_ = floorDiv(static_cast<int64_t>(std::floor(lo)), bin) - 1;
        const int64_t j1 = floorDiv(static_cast<int64_t>(std::ceil(hi)), bin) + 2;
        std::vector<double> tri(static_cast<size_t>(j1 - j0_ + 2 * half + 1));
        const double norm = 1.0 / (static_cast<double>(bin) * static_cast<double>(bin));
        for (size_t q = 0; q < tri.size(); ++q)
        {
            const int64_t c = (j0_ - half + static_cast<int64_t>(q)) * bin;
            double acc = 0.0;
            for (int64_t s = c - bin + 1; s < c + bin; ++s)
                acc += static_cast<double>(bin - std::abs(s - c)) * sample(s);
            tri[q] = acc * norm;
        }
        lf_.resize(static_cast<size_t>(j1 - j0_ + 1));
        for (size_t q = 0; q < lf_.size(); ++q)
        {
            double acc = 0.0;
            for (size_t k = 0; k < taps.size(); ++k)
                acc += taps[k] * tri[q + k];
            lf_[q] = acc;
        }
    }

    double at(double p) const
    {
        const double u = p / static_cast<double>(bin_);
        const double fj = std::floor(u);
        const auto q = std::clamp<int64_t>(static_cast<int64_t>(fj) - j0_, 0, static_cast<int64_t>(lf_.size()) - 2);
        const double f = u - fj;
        return (1.0 - f) * lf_[static_cast<size_t>(q)] + f * lf_[static_cast<size_t>(q + 1)];
    }

    /// Edge-replicated source sample (the PSOLA path's view of the data outside [0, n)).
    double sample(int64_t s) const
    {
        if (x_.empty())
            return 0.0;
        return static_cast<double>(x_[static_cast<size_t>(std::clamp<int64_t>(s, 0, static_cast<int64_t>(x_.size()) - 1))]);
    }

private:
    const std::vector<float>& x_;
    int64_t bin_;
    int64_t j0_ = 0;
    std::vector<double> lf_;
};

double rigidSample(const std::vector<float>& x, int64_t s)
{
    return (s >= 0 && s < static_cast<int64_t>(x.size())) ? static_cast<double>(x[static_cast<size_t>(s)]) : 0.0;
}

struct Grain
{
    double t;          ///< output centre
    size_t idx;        ///< analysis mark
    bool unity = true; ///< ratio exactly 1 at this mark (level match leaves it alone)
};
} // namespace

// ---- maps -----------------------------------------------------------------------------------------

double PitchMap::centsAtExact(double src) const
{
    if (cents.empty())
        return 0.0;
    if (src <= static_cast<double>(cents.front().first))
        return static_cast<double>(cents.front().second);
    if (src >= static_cast<double>(cents.back().first))
        return static_cast<double>(cents.back().second);
    const auto it = std::upper_bound(cents.begin(), cents.end(), src,
                                     [](double v, const std::pair<int64_t, float>& k) { return v < static_cast<double>(k.first); });
    const auto& k1 = *it;
    const auto& k0 = *(it - 1);
    return static_cast<double>(k0.second) + (src - static_cast<double>(k0.first)) *
                                                (static_cast<double>(k1.second) - static_cast<double>(k0.second)) /
                                                static_cast<double>(k1.first - k0.first);
}

float PitchMap::centsAt(int64_t src) const { return static_cast<float>(centsAtExact(static_cast<double>(src))); }

double TimeMap::outAtExact(double src) const
{
    if (srcToOut.empty())
        return src;
    const auto& f = srcToOut.front();
    const auto& l = srcToOut.back();
    if (src <= static_cast<double>(f.first))
        return static_cast<double>(f.second) + (src - static_cast<double>(f.first));
    if (src >= static_cast<double>(l.first))
        return static_cast<double>(l.second) + (src - static_cast<double>(l.first));
    const auto it = std::upper_bound(srcToOut.begin(), srcToOut.end(), src,
                                     [](double v, const std::pair<int64_t, int64_t>& k) { return v < static_cast<double>(k.first); });
    const auto& k1 = *it;
    const auto& k0 = *(it - 1);
    // Multiply before dividing: a slope-1 stretch then maps integers exactly.
    return static_cast<double>(k0.second) +
           (src - static_cast<double>(k0.first)) * static_cast<double>(k1.second - k0.second) /
               static_cast<double>(k1.first - k0.first);
}

double TimeMap::srcAtExact(double out) const
{
    if (srcToOut.empty())
        return out;
    const auto& f = srcToOut.front();
    const auto& l = srcToOut.back();
    if (out <= static_cast<double>(f.second))
        return static_cast<double>(f.first) + (out - static_cast<double>(f.second));
    if (out >= static_cast<double>(l.second))
        return static_cast<double>(l.first) + (out - static_cast<double>(l.second));
    const auto it = std::upper_bound(srcToOut.begin(), srcToOut.end(), out,
                                     [](double v, const std::pair<int64_t, int64_t>& k) { return v < static_cast<double>(k.second); });
    const auto& k1 = *it;
    const auto& k0 = *(it - 1);
    return static_cast<double>(k0.first) +
           (out - static_cast<double>(k0.second)) * static_cast<double>(k1.first - k0.first) /
               static_cast<double>(k1.second - k0.second);
}

int64_t TimeMap::outAt(int64_t src) const { return std::llround(outAtExact(static_cast<double>(src))); }
int64_t TimeMap::srcAt(int64_t out) const { return std::llround(srcAtExact(static_cast<double>(out))); }

// ---- engine ---------------------------------------------------------------------------------------

GrainEngine::GrainEngine(double sampleRate)
    : sr_(sampleRate), lfBin_(std::max<int64_t>(1, std::llround(kLfBinSec * sampleRate)))
{
    const double binRate = sr_ / static_cast<double>(lfBin_);
    const double fc = kLfCutoffHz / binRate; // cycles per bin
    lfTaps_.resize(2 * kLfHalfTaps + 1);
    double sum = 0.0;
    for (int k = -kLfHalfTaps; k <= kLfHalfTaps; ++k)
    {
        const double x = static_cast<double>(k);
        const double sinc = k == 0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * x) / (kPi * x);
        const double ph = kPi * (x + kLfHalfTaps) / kLfHalfTaps; // Blackman over [0, 2 * half]
        const double w = 0.42 - 0.5 * std::cos(ph) + 0.08 * std::cos(2.0 * ph);
        lfTaps_[static_cast<size_t>(k + kLfHalfTaps)] = sinc * w;
        sum += sinc * w;
    }
    for (auto& t : lfTaps_)
        t /= sum;
}

int64_t GrainEngine::outputLength(const AudioBuffer& in, const std::vector<Segment>& segments, const PitchMap& pitch,
                                  const TimeMap& time) const
{
    return Planner(sr_, static_cast<int64_t>(in.frames()), segments, pitch, time).plan().length;
}

void GrainEngine::process(const AudioBuffer& in, const PitchMarks& pmarks, const std::vector<Segment>& segments,
                          const PitchMap& pitch, const TimeMap& time, AudioBuffer& out, int64_t outStart,
                          int64_t outEnd) const
{
    const size_t nch = in.data.size();
    const int64_t outLen = std::max<int64_t>(0, outEnd - outStart);
    out.sampleRate = in.sampleRate;
    out.channels = in.channels;
    out.data.assign(nch, std::vector<float>(static_cast<size_t>(outLen), 0.f));
    if (outLen == 0 || nch == 0)
        return;

    const auto n = static_cast<int64_t>(in.frames());
    const Planner planner(sr_, n, segments, pitch, time);
    const Layout layout = planner.plan();
    const auto& regions = layout.regions;
    const auto& segs = planner.segments();
    const auto classAt = [&](double p) {
        const auto it = std::upper_bound(segs.begin(), segs.end(), p,
                                         [](double v, const Segment& s) { return v < static_cast<double>(s.start); });
        return it == segs.begin() ? SegmentClass::Silence : (it - 1)->cls;
    };

    // Crossfade zone lengths: zone k lies inside the rigid region at boundary k (between regions k-1
    // and k), so shiftable audio is never blended with an unshifted copy of itself. A rigid region
    // shorter than its zones shares its length between them.
    const auto F = std::max<int64_t>(1, std::llround((debug_.crossfadeSec >= 0.0 ? debug_.crossfadeSec : kCrossfadeSec) * sr_));
    std::vector<int64_t> zone(regions.size() + 1, 0);
    for (size_t k = 1; k < regions.size(); ++k)
    {
        const Region& l = regions[k - 1];
        const Region& rr = regions[k];
        if (l.shift == rr.shift)
            continue; // (two shiftable regions never touch; two rigid ones are merged)
        const Region& rigid = l.shift ? rr : l;
        const size_t rigidIdx = l.shift ? k : k - 1;
        const int sides = (rigidIdx > 0 && regions[rigidIdx - 1].shift) + (rigidIdx + 1 < regions.size() && regions[rigidIdx + 1].shift);
        zone[k] = std::min(F, (rigid.B1 - rigid.B0) / std::max(1, sides));
    }

    auto* dbg = debug_.stats;
    const double ws = debug_.windowScale > 0.0 ? debug_.windowScale : kGrainHalfScale;
    for (size_t ri = 0; ri < regions.size(); ++ri)
    {
        const Region& r = regions[ri];
        if (dbg)
            dbg->regions.push_back({r.a, r.b, r.B0, r.B1, r.shift, false, 0, 0, 0, zone[ri], zone[ri + 1]});
        if (!r.shift)
        {
            const int64_t zIn = (ri > 0 && regions[ri - 1].shift) ? zone[ri] : 0;
            const int64_t zOut = (ri + 1 < regions.size() && regions[ri + 1].shift) ? zone[ri + 1] : 0;
            const int64_t lo = std::max(outStart, r.B0 + zIn), hi = std::min(outEnd, r.B1 - zOut);
            const int64_t off = r.rigidOffset();
            for (size_t c = 0; c < nch; ++c)
                for (int64_t t = lo; t < hi; ++t)
                {
                    const int64_t s = t - off;
                    out.data[c][static_cast<size_t>(t - outStart)] =
                        (s >= 0 && s < n) ? in.data[c][static_cast<size_t>(s)] : 0.f;
                }
            continue;
        }

        const int64_t zPrev = zone[ri], zNext = zone[ri + 1];
        const int64_t lo = std::max(outStart, r.B0 - zPrev), hi = std::min(outEnd, r.B1 + zNext);
        if (lo >= hi)
            continue;

        // --- analysis marks: region marks, missed marks bridged, virtual marks past both edges ---
        std::vector<double> G;
        bool noPitch = false;
        size_t anchor = 0; // first real mark: synthesis is walked out from it, so onsets keep their timing
        {
            std::vector<double> M;
            const auto first = std::lower_bound(pmarks.marks.begin(), pmarks.marks.end(), r.a);
            for (auto it = first; it != pmarks.marks.end() && *it < r.b; ++it)
                M.push_back(static_cast<double>(*it));
            for (size_t i = 0; i < M.size(); ++i)
            {
                G.push_back(M[i]);
                if (i + 1 >= M.size())
                    break;
                const double d = M[i + 1] - M[i];
                double nb[4];
                int cnt = 0;
                for (long k : {-2L, -1L, 1L, 2L})
                {
                    const long q = static_cast<long>(i) + k;
                    if (q >= 0 && q + 1 < static_cast<long>(M.size()))
                        nb[cnt++] = M[static_cast<size_t>(q + 1)] - M[static_cast<size_t>(q)];
                }
                if (cnt == 0 || classAt(M[i]) != SegmentClass::Voiced || classAt(M[i + 1]) != SegmentClass::Voiced)
                    continue;
                std::sort(nb, nb + cnt);
                const double local = (cnt % 2) ? nb[cnt / 2] : 0.5 * (nb[cnt / 2 - 1] + nb[cnt / 2]);
                if (d > kGapFactor * local)
                {
                    const auto k = std::max<int64_t>(2, std::llround(d / local));
                    for (int64_t q = 1; q < k; ++q)
                    {
                        G.push_back(M[i] + d * static_cast<double>(q) / static_cast<double>(k));
                        if (dbg)
                        {
                            dbg->gapMarkPos.push_back(G.back());
                            ++dbg->regions.back().gapMarks;
                        }
                    }
                }
            }
            if (dbg)
                dbg->regions.back().realMarks = static_cast<int>(M.size());
            if (G.size() < 2)
            {
                // No usable marks: a fixed global grid, time-stretch only.
                noPitch = true;
                G.clear();
                const auto P = std::max<int64_t>(1, std::llround(kFallbackPeriodSec * sr_));
                for (int64_t g = floorDiv(r.a, P) * P; g < r.b; g += P)
                    G.push_back(static_cast<double>(g));
                if (G.size() < 2)
                    G.push_back(G.back() + static_cast<double>(P));
            }
            const size_t coreMarks = G.size();
            const double p0 = G[1] - G[0];
            const double reachLo = static_cast<double>(r.a - zPrev) - kEdgePeriods * p0;
            int guard = 0;
            while (G.front() > reachLo && guard++ < 4096)
            {
                G.insert(G.begin(), G.front() - p0);
                ++anchor;
            }
            const double pn = G[G.size() - 1] - G[G.size() - 2];
            const double reachHi = static_cast<double>(r.b + zNext) + kEdgePeriods * pn;
            guard = 0;
            while (G.back() < reachHi && guard++ < 4096)
                G.push_back(G.back() + pn);
            if (dbg)
            {
                dbg->regions.back().noPitch = noPitch;
                dbg->regions.back().edgeMarks = static_cast<int>(G.size() - coreMarks);
            }
        }
        double maxInterval = 0.0;
        for (size_t i = 1; i < G.size(); ++i)
            maxInterval = std::max(maxInterval, G[i] - G[i - 1]);
        const auto halfL = [&](size_t i) { return i > 0 ? G[i] - G[i - 1] : G[1] - G[0]; };
        const auto halfR = [&](size_t i) { return i + 1 < G.size() ? G[i + 1] - G[i] : G[i] - G[i - 1]; };
        // Grain window half-lengths: kGrainHalfScale x the intervals to the neighbouring marks (a debug
        // windowScale overrides the scale). Window-sum normalisation keeps ratio 1 an identity.
        const double capLo = static_cast<double>(r.a), capHi = static_cast<double>(r.b);
        const auto winL = [&](size_t i) {
            const double w = ws * halfL(i);
            return debug_.edgeGrainCap ? std::min(w, std::max(0.5 * halfL(i), G[i] - capLo)) : w;
        };
        const auto winR = [&](size_t i) {
            const double w = ws * halfR(i);
            return debug_.edgeGrainCap ? std::min(w, std::max(0.5 * halfR(i), capHi - G[i])) : w;
        };

        // --- synthesis marks, walked out from the anchor over the whole region (never from the
        // requested range). Step = the selected mark's own period / ratio: at ratio 1 this walks the
        // analysis marks exactly, so grains stay phase-aligned with their neighbours. ---
        std::vector<Grain> grains;
        {
            const double zoneLo = static_cast<double>(r.B0 - zPrev), zoneHi = static_cast<double>(r.B1 + zNext);
            const double stopLo = zoneLo - ws * maxInterval, stopHi = zoneHi + ws * maxInterval;
            const auto nearest = [&](double u) {
                auto k = static_cast<size_t>(std::upper_bound(G.begin(), G.end(), u) - G.begin());
                k = std::clamp<size_t>(k == 0 ? 0 : k - 1, 0, G.size() - 2);
                return (u - G[k] <= G[k + 1] - u) ? k : k + 1;
            };
            const auto ratioAt = [&](double u) {
                double c = noPitch ? 0.0 : pitch.centsAtExact(u);
                const double uc = std::clamp(u, static_cast<double>(r.a), static_cast<double>(r.b - 1));
                for (const auto& o : r.overrides)
                    if (!noPitch && uc >= static_cast<double>(o.a) && uc < static_cast<double>(o.b))
                        c = o.cents;
                return std::exp2(c / 1200.0);
            };
            const auto touches = [&](const Grain& g) {
                return g.t + winR(g.idx) > zoneLo && g.t - winL(g.idx) < zoneHi;
            };
            const double tA = outOf(r, time, G[anchor]);
            const size_t cap = 64 + 64 * (G.size() + static_cast<size_t>((stopHi - stopLo) / std::max(1.0, G[1] - G[0])));
            std::vector<Grain> back;
            double t = tA;
            while (t > stopLo && back.size() < cap)
            {
                const double u = srcOf(r, time, t);
                const size_t idx = nearest(u);
                t -= halfL(idx) / ratioAt(u);
                if (t <= stopLo)
                    break;
                const double ut = srcOf(r, time, t);
                const Grain g{t, nearest(ut), ratioAt(ut) == 1.0};
                if (touches(g))
                    back.push_back(g);
            }
            grains.assign(back.rbegin(), back.rend());
            t = tA;
            while (t < stopHi && grains.size() < cap + back.size())
            {
                const double u = srcOf(r, time, t);
                const size_t idx = nearest(u);
                const double ratio = ratioAt(u);
                const Grain g{t, idx, ratio == 1.0};
                if (touches(g))
                    grains.push_back(g);
                t += halfR(idx) / ratio;
            }
        }

        // --- level match (voice band only). Window-sum normalisation averages overlapping grains of
        // different waveform phase, so the output level drifts with the ratio (-10..0 dB). Per
        // synthesis mark k: g_k = sqrt(E_src / E_out), E_src = mean square of the source voice band over
        // 2 analysis periods around its mark, E_out = mean square of the normalised output over the
        // matching 2 synthesis periods around t_k; clamped to +/-12 dB, smoothed over the global mark
        // sequence (Hann, +/-12.5 ms, fixed order), interpolated linearly between marks. Everything
        // derives from the global grain list; the voice band is rendered over a margin around [lo, hi)
        // covering the kernel plus the measurement windows, so sub-ranges stay bit-identical. ---
        const size_t ng = grains.size();
        std::vector<double> pout(ng, 1.0);
        double maxSp = 1.0;
        for (size_t k = 0; k < ng; ++k)
        {
            const double tp = k > 0 ? grains[k - 1].t : grains[k].t - (ng > 1 ? grains[1].t - grains[0].t : 1.0);
            const double tn = k + 1 < ng ? grains[k + 1].t : grains[k].t + (ng > 1 ? grains[k].t - grains[k - 1].t : 1.0);
            pout[k] = std::max(1.0, 0.5 * (tn - tp));
            maxSp = std::max(maxSp, pout[k]);
        }
        const double H = (debug_.levelKernelHalfSec > 0.0 ? debug_.levelKernelHalfSec : kLevelKernelHalfSec) * sr_;
        // Smoothed gains are needed for marks within maxSp of [lo, hi) (interpolation neighbours), raw
        // gains for marks within H of those, voice-band output over each raw mark's window.
        const double needLo = static_cast<double>(lo) - maxSp, needHi = static_cast<double>(hi) + maxSp;
        const double rawLo = needLo - H, rawHi = needHi + H;
        const int64_t elo = static_cast<int64_t>(std::floor(rawLo - maxSp)) - 1;
        const int64_t ehi = static_cast<int64_t>(std::ceil(rawHi + maxSp)) + 1;
        size_t raw0 = ng, raw1 = 0; // raw-needed marks [raw0, raw1)
        for (size_t k = 0; k < ng; ++k)
            if (grains[k].t >= rawLo && grains[k].t <= rawHi)
            {
                raw0 = std::min(raw0, k);
                raw1 = k + 1;
            }
        if (raw0 > raw1)
            raw0 = raw1;
        const auto srcHalf = [&](size_t idx) { return 0.5 * (halfL(idx) + halfR(idx)); };

        // Grains touching the extended range; accumulated in ascending grain order whatever the range.
        std::vector<Grain> live;
        for (const auto& g : grains)
            if (g.t + winR(g.idx) > static_cast<double>(elo) && g.t - winL(g.idx) < static_cast<double>(ehi))
                live.push_back(g);

        // --- source span needed (grain reads, level windows, local-mean reads incl. rigid zones) ---
        double spanLo = srcOf(r, time, static_cast<double>(lo)), spanHi = srcOf(r, time, static_cast<double>(hi));
        int64_t hfLo = static_cast<int64_t>(std::floor(spanLo)), hfHi = static_cast<int64_t>(std::ceil(spanHi));
        for (const auto& g : live)
        {
            const double D = G[g.idx] - g.t;
            hfLo = std::min(hfLo, static_cast<int64_t>(std::floor(static_cast<double>(elo) + D)) - kSincHalf - 1);
            hfHi = std::max(hfHi, static_cast<int64_t>(std::ceil(static_cast<double>(ehi) + D)) + kSincHalf + 1);
        }
        for (size_t k = raw0; k < raw1; ++k)
        {
            const double m = G[grains[k].idx], h = srcHalf(grains[k].idx);
            hfLo = std::min(hfLo, static_cast<int64_t>(std::floor(m - h)) - 1);
            hfHi = std::max(hfHi, static_cast<int64_t>(std::ceil(m + h)) + 1);
        }
        const int64_t offPrev = zPrev > 0 ? regions[ri - 1].rigidOffset() : 0;
        const int64_t offNext = zNext > 0 ? regions[ri + 1].rigidOffset() : 0;
        for (int64_t off : {offPrev, offNext})
        {
            spanLo = std::min(spanLo, static_cast<double>(lo - off));
            spanHi = std::max(spanHi, static_cast<double>(hi - off));
        }
        spanLo = std::min(spanLo, static_cast<double>(hfLo));
        spanHi = std::max(spanHi, static_cast<double>(hfHi));

        // --- per-grain constants shared by all channels: fractional-read taps ---
        struct GrainTaps
        {
            int64_t Dint;
            bool exact;
            double taps[2 * kSincHalf];
        };
        std::vector<GrainTaps> gt(live.size());
        const double i0b = besselI0(kKaiserBeta);
        for (size_t gi = 0; gi < live.size(); ++gi)
        {
            const double D = G[live[gi].idx] - live[gi].t;
            const double Df = std::floor(D);
            auto& T = gt[gi];
            T.Dint = static_cast<int64_t>(Df);
            const double delta = D - Df;
            T.exact = delta == 0.0;
            if (T.exact)
                continue;
            double sum = 0.0;
            for (int k = -kSincHalf + 1; k <= kSincHalf; ++k)
            {
                const double x = static_cast<double>(k) - delta;
                const double sinc = std::sin(kPi * x) / (kPi * x);
                const double z = x / kSincHalf;
                const double w = besselI0(kKaiserBeta * std::sqrt(std::max(0.0, 1.0 - z * z))) / i0b;
                T.taps[k + kSincHalf - 1] = sinc * w;
                sum += sinc * w;
            }
            for (double& v : T.taps)
                v /= sum;
        }

        // --- normalised voice band per channel over [elo, ehi); level energies summed over channels
        // (one gain for all channels: identical grains per channel) ---
        const size_t elen = static_cast<size_t>(ehi - elo);
        std::vector<double> den(elen, 0.0);
        std::vector<std::vector<double>> hfOut(nch, std::vector<double>(elen, 0.0));
        std::vector<LocalMean> means;
        means.reserve(nch);
        std::vector<double> eSrc(ng, 0.0), eOut(ng, 0.0);
        std::vector<double> hf(static_cast<size_t>(hfHi - hfLo + 1));
        for (size_t c = 0; c < nch; ++c)
        {
            means.emplace_back(in.data[c], lfBin_, lfTaps_, spanLo, spanHi);
            const LocalMean& lm = means.back();
            for (int64_t s = hfLo; s <= hfHi; ++s)
                hf[static_cast<size_t>(s - hfLo)] = lm.sample(s) - lm.at(static_cast<double>(s));
            auto& num = hfOut[c];

            for (size_t gi = 0; gi < live.size(); ++gi)
            {
                const auto& g = live[gi];
                const auto& T = gt[gi];
                const double L = winL(g.idx), R = winR(g.idx);
                const int64_t n0 = std::max(elo, static_cast<int64_t>(std::floor(g.t - L)) + 1);
                const int64_t n1 = std::min(ehi, static_cast<int64_t>(std::ceil(g.t + R)));
                for (int64_t t = n0; t < n1; ++t)
                {
                    const double tau = static_cast<double>(t) - g.t;
                    double w;
                    if (tau < 0.0)
                        w = tau > -L ? 0.5 + 0.5 * std::cos(kPi * tau / L) : 0.0;
                    else
                        w = tau < R ? 0.5 + 0.5 * std::cos(kPi * tau / R) : 0.0;
                    if (w <= 0.0)
                        continue;
                    const int64_t base = t + T.Dint - hfLo;
                    double v;
                    if (T.exact)
                        v = hf[static_cast<size_t>(base)];
                    else
                    {
                        v = 0.0;
                        for (int k = 0; k < 2 * kSincHalf; ++k)
                            v += T.taps[k] * hf[static_cast<size_t>(base - kSincHalf + 1 + k)];
                    }
                    const auto q = static_cast<size_t>(t - elo);
                    num[q] += w * v;
                    if (c == 0)
                        den[q] += w;
                }
            }
            if (c == 0)
                for (auto& d : den)
                    d = std::max(d, kNormFloor);
            for (size_t q = 0; q < elen; ++q)
                num[q] /= den[q];

            for (size_t k = raw0; k < raw1; ++k)
            {
                const double m = G[grains[k].idx], h = srcHalf(grains[k].idx);
                double e = 0.0;
                int64_t cnt = 0;
                for (int64_t s = static_cast<int64_t>(std::ceil(m - h)); static_cast<double>(s) < m + h; ++s, ++cnt)
                    e += hf[static_cast<size_t>(s - hfLo)] * hf[static_cast<size_t>(s - hfLo)];
                eSrc[k] += e / static_cast<double>(std::max<int64_t>(1, cnt));
                const double t = grains[k].t, po = pout[k];
                e = 0.0;
                cnt = 0;
                for (int64_t s = static_cast<int64_t>(std::ceil(t - po)); static_cast<double>(s) < t + po; ++s, ++cnt)
                    e += num[static_cast<size_t>(s - elo)] * num[static_cast<size_t>(s - elo)];
                eOut[k] += e / static_cast<double>(std::max<int64_t>(1, cnt));
            }
        }
        std::vector<double> graw(ng, 1.0), gsm(ng, 1.0);
        for (size_t k = raw0; k < raw1; ++k)
            graw[k] = std::clamp(std::sqrt((eSrc[k] + kLevelEps) / (eOut[k] + kLevelEps)), kLevelMinGain, kLevelMaxGain);
        size_t need0 = ng, need1 = 0;
        for (size_t k = raw0; k < raw1; ++k)
        {
            if (grains[k].t < needLo || grains[k].t > needHi)
                continue;
            need0 = std::min(need0, k);
            need1 = k + 1;
            double acc = 0.0, wsum = 0.0;
            bool unity = true;
            for (size_t j = raw0; j < raw1; ++j)
            {
                const double d = grains[j].t - grains[k].t;
                if (d <= -H || d >= H)
                    continue;
                const double w = 0.5 + 0.5 * std::cos(kPi * d / H);
                acc += w * graw[j];
                wsum += w;
                unity = unity && grains[j].unity;
            }
            // Ratio exactly 1 across the kernel (pure stretch, no-marks fallback): grains overlap in
            // phase, so the level is already right; leave it bit-for-bit unscaled.
            gsm[k] = unity ? 1.0 : acc / wsum;
            if (debug_.disableLevelMatch)
                gsm[k] = 1.0;
            if (dbg)
            {
                const double rw = std::sqrt((eSrc[k] + kLevelEps) / (eOut[k] + kLevelEps));
                dbg->gains.push_back({grains[k].t, rw, gsm[k], rw < kLevelMinGain || rw > kLevelMaxGain, grains[k].unity});
            }
        }
        const auto gainAt = [&](double t) {
            if (need0 >= need1)
                return 1.0;
            if (t <= grains[need0].t)
                return gsm[need0];
            if (t >= grains[need1 - 1].t)
                return gsm[need1 - 1];
            size_t k = need0;
            while (k + 2 < need1 && grains[k + 1].t <= t)
                ++k;
            const double f = (t - grains[k].t) / (grains[k + 1].t - grains[k].t);
            return (1.0 - f) * gsm[k] + f * gsm[k + 1];
        };
        std::vector<double> gainBuf(static_cast<size_t>(hi - lo));
        {
            size_t k = need0;
            for (int64_t t = lo; t < hi; ++t)
            {
                const double tt = static_cast<double>(t);
                if (need0 < need1 && tt > grains[need0].t && tt < grains[need1 - 1].t)
                {
                    while (k + 2 < need1 && grains[k + 1].t <= tt)
                        ++k;
                    const double f = (tt - grains[k].t) / (grains[k + 1].t - grains[k].t);
                    gainBuf[static_cast<size_t>(t - lo)] = (1.0 - f) * gsm[k] + f * gsm[k + 1];
                }
                else
                    gainBuf[static_cast<size_t>(t - lo)] = gainAt(tt);
            }
        }

        for (size_t c = 0; c < nch; ++c)
        {
            const LocalMean& lm = means[c];
            for (int64_t t = lo; t < hi; ++t)
            {
                const double hfP = hfOut[c][static_cast<size_t>(t - elo)] * gainBuf[static_cast<size_t>(t - lo)];
                const double lfP = lm.at(srcOf(r, time, static_cast<double>(t)));
                double y = hfP + lfP;
                // Inside a rigid neighbour's zone: equal-power for the voice band (shifted vs unshifted
                // is incoherent), linear for the coherent local mean (DC / rumble stay level).
                const auto blend = [&](int64_t off, double g) {
                    const int64_t s = t - off;
                    const double xr = rigidSample(in.data[c], s);
                    const double lfR = lm.at(static_cast<double>(s));
                    return std::sin(0.5 * kPi * g) * hfP + std::cos(0.5 * kPi * g) * (xr - lfR) + g * lfP + (1.0 - g) * lfR;
                };
                if (t < r.B0)
                    y = blend(offPrev, (static_cast<double>(t - (r.B0 - zPrev)) + 0.5) / static_cast<double>(zPrev));
                else if (t >= r.B1)
                    y = blend(offNext, (static_cast<double>(r.B1 + zNext - t) - 0.5) / static_cast<double>(zNext));
                out.data[c][static_cast<size_t>(t - outStart)] = static_cast<float>(y);
            }
        }
    }
}
} // namespace hvda
