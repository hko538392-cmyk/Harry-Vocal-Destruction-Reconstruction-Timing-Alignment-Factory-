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
constexpr int kSincHalf = 8;                     ///< fractional read: 16-tap Kaiser-windowed sinc
constexpr double kKaiserBeta = 8.0;
constexpr double kLfBinSec = 0.001;   ///< local-mean bins (triangle-averaged, ~1 kHz rate)
constexpr int kLfHalfTaps = 200;      ///< +/- 200 bins (~200 ms) zero-phase lowpass
constexpr double kLfCutoffHz = 35.0;  ///< local mean = everything below ~35 Hz (DC, rumble)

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
    bool override = false; ///< isolated creak: constant cents from the nearest voiced segment
    double overrideCents = 0.0;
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
        struct Piece
        {
            int64_t a, b;
            bool shift, override;
            double cents;
        };
        std::vector<Piece> pieces;
        size_t i = 0;
        while (i < segs_.size())
        {
            if (!isShiftable(segs_[i].cls))
            {
                pieces.push_back({segs_[i].start, segs_[i].end, false, false, 0.0});
                ++i;
                continue;
            }
            size_t j = i;
            bool hasVoiced = false;
            while (j < segs_.size() && isShiftable(segs_[j].cls))
                hasVoiced |= segs_[j++].cls == SegmentClass::Voiced;
            bool override = false, rigidRun = false;
            double cents = 0.0;
            if (!hasVoiced)
            {
                override = isolatedCreakCents(segs_[i].start, segs_[j - 1].end, cents);
                rigidRun = !override;
            }
            for (size_t k = i; k < j; ++k)
            {
                const auto& s = segs_[k];
                const bool zeroPitch = override ? cents == 0.0 : pitchZero(s.start, s.end);
                const bool identity = rigidRun || (zeroPitch && timeTranslation(s.start, s.end));
                pieces.push_back({s.start, s.end, !identity, override, cents});
            }
            i = j;
        }

        Layout L;
        for (const auto& p : pieces)
        {
            if (!L.regions.empty())
            {
                auto& r = L.regions.back();
                if (r.shift == p.shift && (!p.shift || (r.override == p.override && r.overrideCents == p.cents)))
                {
                    r.b = p.b;
                    continue;
                }
            }
            Region r;
            r.a = p.a;
            r.b = p.b;
            r.shift = p.shift;
            r.override = p.override;
            r.overrideCents = p.cents;
            L.regions.push_back(r);
        }
        if (L.regions.empty())
            return L;

        int64_t B = std::llround(time_.outAtExact(static_cast<double>(L.regions.front().a)));
        for (auto& r : L.regions)
        {
            r.B0 = B;
            const int64_t len = r.b - r.a;
            if (!r.shift)
                B += len;
            else
            {
                const int64_t target = std::llround(time_.outAtExact(static_cast<double>(r.b)));
                const auto minLen = std::max<int64_t>(1, static_cast<int64_t>(kMinVoicedOutFraction * static_cast<double>(len)));
                B = std::max(target, B + minLen);
                r.Qa = time_.outAtExact(static_cast<double>(r.a));
                const double Qb = time_.outAtExact(static_cast<double>(r.b));
                if (Qb > r.Qa)
                    r.scale = static_cast<double>(B - r.B0) / (Qb - r.Qa);
                else
                {
                    r.useMap = false;
                    r.scale = static_cast<double>(B - r.B0) / static_cast<double>(len);
                }
            }
            r.B1 = B;
        }
        L.length = B;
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
    bool timeTranslation(int64_t a, int64_t b) const
    {
        const double off = time_.outAtExact(static_cast<double>(a)) - static_cast<double>(a);
        if (off != std::floor(off) || time_.outAtExact(static_cast<double>(b)) - static_cast<double>(b) != off)
            return false;
        for (const auto& k : time_.srcToOut)
            if (k.first > a && k.first < b && static_cast<double>(k.second - k.first) != off)
                return false;
        return true;
    }

    /// Ruling: a Creak run with no Voiced segment takes the PitchMap value at the nearest point of the
    /// nearest Voiced segment within 300 ms (edge to edge; ties prefer the earlier one).
    bool isolatedCreakCents(int64_t a, int64_t b, double& cents) const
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
    double t;   ///< output centre
    size_t idx; ///< analysis mark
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
    const auto F = std::max<int64_t>(1, std::llround(kCrossfadeSec * sr_));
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

    for (size_t ri = 0; ri < regions.size(); ++ri)
    {
        const Region& r = regions[ri];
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
                        G.push_back(M[i] + d * static_cast<double>(q) / static_cast<double>(k));
                }
            }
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
        }
        double maxInterval = 0.0;
        for (size_t i = 1; i < G.size(); ++i)
            maxInterval = std::max(maxInterval, G[i] - G[i - 1]);
        const auto halfL = [&](size_t i) { return i > 0 ? G[i] - G[i - 1] : G[1] - G[0]; };
        const auto halfR = [&](size_t i) { return i + 1 < G.size() ? G[i + 1] - G[i] : G[i] - G[i - 1]; };

        // --- synthesis marks, walked out from the anchor over the whole region (never from the
        // requested range). Step = the selected mark's own period / ratio: at ratio 1 this walks the
        // analysis marks exactly, so grains stay phase-aligned with their neighbours. ---
        std::vector<Grain> grains;
        {
            const double zoneLo = static_cast<double>(r.B0 - zPrev), zoneHi = static_cast<double>(r.B1 + zNext);
            const double stopLo = zoneLo - maxInterval, stopHi = zoneHi + maxInterval;
            const auto nearest = [&](double u) {
                auto k = static_cast<size_t>(std::upper_bound(G.begin(), G.end(), u) - G.begin());
                k = std::clamp<size_t>(k == 0 ? 0 : k - 1, 0, G.size() - 2);
                return (u - G[k] <= G[k + 1] - u) ? k : k + 1;
            };
            const auto ratioAt = [&](double u) {
                const double c = noPitch ? 0.0 : (r.override ? r.overrideCents : pitch.centsAtExact(u));
                return std::exp2(c / 1200.0);
            };
            const auto touches = [&](const Grain& g) {
                return g.t + halfR(g.idx) > zoneLo && g.t - halfL(g.idx) < zoneHi;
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
                const Grain g{t, nearest(srcOf(r, time, t))};
                if (touches(g))
                    back.push_back(g);
            }
            grains.assign(back.rbegin(), back.rend());
            t = tA;
            while (t < stopHi && grains.size() < cap + back.size())
            {
                const double u = srcOf(r, time, t);
                const size_t idx = nearest(u);
                const Grain g{t, idx};
                if (touches(g))
                    grains.push_back(g);
                t += halfR(idx) / ratioAt(u);
            }
        }

        // Only grains touching [lo, hi) matter for this call; their contribution to each sample is
        // accumulated in ascending grain order whatever the range, so sums are bit-identical.
        std::vector<Grain> live;
        for (const auto& g : grains)
            if (g.t + halfR(g.idx) > static_cast<double>(lo) && g.t - halfL(g.idx) < static_cast<double>(hi))
                live.push_back(g);

        // --- source span needed (grain reads + local-mean reads incl. rigid neighbours' zones) ---
        double spanLo = srcOf(r, time, static_cast<double>(lo)), spanHi = srcOf(r, time, static_cast<double>(hi));
        int64_t hfLo = static_cast<int64_t>(std::floor(spanLo)), hfHi = static_cast<int64_t>(std::ceil(spanHi));
        for (const auto& g : live)
        {
            const double D = G[g.idx] - g.t;
            hfLo = std::min(hfLo, static_cast<int64_t>(std::floor(static_cast<double>(lo) + D)) - kSincHalf - 1);
            hfHi = std::max(hfHi, static_cast<int64_t>(std::ceil(static_cast<double>(hi) + D)) + kSincHalf + 1);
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

        const size_t len = static_cast<size_t>(hi - lo);
        std::vector<double> den(len, 0.0), num(len);
        std::vector<double> hf(static_cast<size_t>(hfHi - hfLo + 1));
        for (size_t c = 0; c < nch; ++c)
        {
            const LocalMean lm(in.data[c], lfBin_, lfTaps_, spanLo, spanHi);
            for (int64_t s = hfLo; s <= hfHi; ++s)
                hf[static_cast<size_t>(s - hfLo)] = lm.sample(s) - lm.at(static_cast<double>(s));
            std::fill(num.begin(), num.end(), 0.0);

            for (size_t gi = 0; gi < live.size(); ++gi)
            {
                const auto& g = live[gi];
                const auto& T = gt[gi];
                const double L = halfL(g.idx), R = halfR(g.idx);
                const int64_t n0 = std::max(lo, static_cast<int64_t>(std::floor(g.t - L)) + 1);
                const int64_t n1 = std::min(hi, static_cast<int64_t>(std::ceil(g.t + R)));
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
                    const auto q = static_cast<size_t>(t - lo);
                    num[q] += w * v;
                    if (c == 0)
                        den[q] += w;
                }
            }

            for (int64_t t = lo; t < hi; ++t)
            {
                const auto q = static_cast<size_t>(t - lo);
                const double hfP = num[q] / std::max(den[q], kNormFloor);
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
