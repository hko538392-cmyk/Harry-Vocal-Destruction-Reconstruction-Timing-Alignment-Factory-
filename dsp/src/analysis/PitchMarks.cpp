#include <hvda/analysis/PitchMarks.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <set>

namespace hvda
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

// --- residual -----------------------------------------------------------------------------------
constexpr double kContextSec = 0.025;     ///< filter context either side of a shiftable run
constexpr double kPreEmphasis = 0.97;     ///< 1 - a z^-1 before LPC (flattens the spectral tilt)
constexpr double kLpcWindowSec = 0.025;   ///< Hann window per LPC frame
constexpr double kLpcHopSec = 0.005;      ///< one predictor per 5 ms (frames on the global grid)
constexpr double kEnvelopeHalfSec = 0.0003; ///< residual envelope smoothing (+/- 0.3 ms)
constexpr double kLpcWhiteNoise = 1e-9;   ///< r[0] *= 1 + this (-90 dB floor: keeps Levinson sane)
constexpr double kLpcLagWindowHz = 100.0; ///< Gaussian lag window: smooths harmonics out of the envelope

// --- voiced: Viterbi over salience peaks -----------------------------------------------------------
constexpr double kMinStep = 0.5;          ///< allowed mark interval, in local periods (no doubling)
constexpr double kMaxStep = 1.6;          ///< (no skipping; longer steps are gaps, see kGapCost)
constexpr double kStepCost = 20.0;        ///< cost per (relative interval deviation)^2
constexpr double kGapCost = 1.0;          ///< cost per period left unmarked (edges and gaps)
constexpr double kCandidateFloor = 0.2;   ///< peaks below this fraction of the local maximum are ignored
constexpr double kMinCrest = 1.6;         ///< "pulsed" residual: median envelope crest factor at the marks ...
constexpr double kPulseClarity = 0.8;     ///< ... or median crest relative to an ideal pulse's (short periods)
constexpr double kSalienceLowpassHz = 3000.0; ///< glottal salience: residual band where the pulse is coherent
constexpr double kLowpassFactor = 1.25;   ///< fallback lowpass cutoff / highest f0 in the segment
constexpr double kHighpassFactor = 0.5;   ///< fallback highpass cutoff / lowest f0 in the segment
constexpr double kFallbackFloor = 0.3;    ///< fallback peaks must reach this fraction of ...
constexpr double kFallbackFloorPeriods = 1.5; ///< ... the maximum within +/- this many periods

// --- creak: non-maximum suppression over residual peaks ----------------------------------------------
constexpr double kCreakMaxHz = 120.0;     ///< minimum mark spacing 1 / this
constexpr double kCreakRel = 0.25;        ///< a pulse must reach this fraction of the local maximum
constexpr double kCreakHalfWindowSec = 0.020;

constexpr double kJoinFraction = 0.5;     ///< marks across a segment join closer than this x period merge

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

/// Analysis span: samples [start, start + x.size()) of the source, all in double.
struct Span
{
    int64_t start = 0;
    std::vector<double> x;        ///< input
    std::vector<double> residual; ///< LPC residual of the pre-emphasised input
    double at(const std::vector<double>& v, int64_t pos) const { return v[static_cast<size_t>(pos - start)]; }
};

/// Levinson-Durbin: predictor a[1..p] (a[0] = 1) for e[i] = sum_k a[k] x[i - k].
std::vector<double> levinson(const std::vector<double>& r, int order)
{
    std::vector<double> a(static_cast<size_t>(order) + 1, 0.0), tmp(a.size());
    a[0] = 1.0;
    double err = r[0];
    if (err <= 0.0)
        return a;
    for (int i = 1; i <= order; ++i)
    {
        double acc = r[static_cast<size_t>(i)];
        for (int j = 1; j < i; ++j)
            acc += a[static_cast<size_t>(j)] * r[static_cast<size_t>(i - j)];
        const double k = -acc / err;
        tmp = a;
        for (int j = 1; j < i; ++j)
            a[static_cast<size_t>(j)] = tmp[static_cast<size_t>(j)] + k * tmp[static_cast<size_t>(i - j)];
        a[static_cast<size_t>(i)] = k;
        err *= (1.0 - k * k);
        if (err <= 0.0)
            break;
    }
    return a;
}

/// Autocorrelation LPC (Hann window, white-noise floor, Gaussian lag window) of the pre-emphasised
/// span, one predictor per 5 ms on the global grid; between two predictor centres the two inverse-
/// filtered outputs are crossfaded. Every operation is odd-symmetric in IEEE arithmetic (negation is
/// exact and rounding is sign-symmetric), so -x gives exactly -residual.
void computeResidual(Span& sp, double sr)
{
    const size_t n = sp.x.size();
    std::vector<double> pre(n);
    for (size_t i = 0; i < n; ++i)
        pre[i] = sp.x[i] - (i > 0 ? kPreEmphasis * sp.x[i - 1] : 0.0);

    const int order = 4 + static_cast<int>(std::lround(sr / 1000.0));
    const auto hop = std::max<int64_t>(1, std::llround(kLpcHopSec * sr));
    const auto half = std::max<int64_t>(order + 1, std::llround(0.5 * kLpcWindowSec * sr));
    const int64_t lo = sp.start, hi = sp.start + static_cast<int64_t>(n);

    sp.residual.assign(n, 0.0);
    std::vector<double> w, r(static_cast<size_t>(order) + 1), lagWindow(r.size());
    for (int lag = 0; lag <= order; ++lag)
    {
        const double a = 2.0 * kPi * kLpcLagWindowHz * lag / sr;
        lagWindow[static_cast<size_t>(lag)] = std::exp(-0.5 * a * a);
    }
    // Predictors at frame centres c = k * hop (global grid); between two centres the residuals of
    // both predictors are crossfaded linearly (switching abruptly would add a transient each hop).
    const auto predictorAt = [&](int64_t c) {
        const int64_t wLo = std::max(lo, c - half), wHi = std::min(hi, c + half);
        if (wHi - wLo <= order)
            return std::vector<double>(static_cast<size_t>(order) + 1, 0.0); // a[0] = 0: no data
        const size_t len = static_cast<size_t>(wHi - wLo);
        w.resize(len);
        for (size_t i = 0; i < len; ++i)
        {
            const double t = static_cast<double>(wLo + static_cast<int64_t>(i) - c) / static_cast<double>(half);
            w[i] = pre[static_cast<size_t>(wLo - lo) + i] * (0.5 + 0.5 * std::cos(kPi * t));
        }
        for (int lag = 0; lag <= order; ++lag)
        {
            double acc = 0.0;
            for (size_t i = static_cast<size_t>(lag); i < len; ++i)
                acc += w[i] * w[i - static_cast<size_t>(lag)];
            r[static_cast<size_t>(lag)] = acc;
        }
        r[0] *= 1.0 + kLpcWhiteNoise;
        for (int lag = 1; lag <= order; ++lag)
            r[static_cast<size_t>(lag)] *= lagWindow[static_cast<size_t>(lag)];
        auto a = levinson(r, order);
        a[0] = 1.0;
        return a;
    };
    const auto filterAt = [&](const std::vector<double>& a, size_t i) {
        double e = a[0] * pre[i];
        for (int j = 1; j <= order && static_cast<size_t>(j) <= i; ++j)
            e += a[static_cast<size_t>(j)] * pre[i - static_cast<size_t>(j)];
        return e;
    };
    const int64_t kFirst = lo / hop; // lo >= 0
    std::vector<double> aLeft = predictorAt(kFirst * hop);
    for (int64_t k = kFirst; k * hop < hi; ++k)
    {
        const std::vector<double> aRight = predictorAt((k + 1) * hop);
        const int64_t segLo = std::max(lo, k * hop), segHi = std::min(hi, (k + 1) * hop);
        for (int64_t pos = segLo; pos < segHi; ++pos)
        {
            const size_t i = static_cast<size_t>(pos - lo);
            const double alpha = static_cast<double>(pos - k * hop) / static_cast<double>(hop);
            sp.residual[i] = (1.0 - alpha) * filterAt(aLeft, i) + alpha * filterAt(aRight, i);
        }
        aLeft = aRight;
    }
}

/// Residual energy envelope: sqrt of the Hann-weighted mean of e^2 over +/- kEnvelopeHalfSec.
/// Polarity-free (a glottal pulse may excite the residual with either sign) and symmetric (no shift).
std::vector<double> envelope(const std::vector<double>& e, double sr)
{
    const auto h = std::max<int64_t>(1, std::llround(kEnvelopeHalfSec * sr));
    std::vector<double> w(static_cast<size_t>(2 * h + 1));
    for (int64_t k = -h; k <= h; ++k)
        w[static_cast<size_t>(k + h)] = 0.5 + 0.5 * std::cos(kPi * static_cast<double>(k) / static_cast<double>(h + 1));
    const auto n = static_cast<int64_t>(e.size());
    std::vector<double> out(e.size());
    for (int64_t i = 0; i < n; ++i)
    {
        double acc = 0.0, ws = 0.0;
        for (int64_t k = std::max(-h, -i); k <= h && i + k < n; ++k)
        {
            const double v = e[static_cast<size_t>(i + k)];
            acc += w[static_cast<size_t>(k + h)] * v * v;
            ws += w[static_cast<size_t>(k + h)];
        }
        out[static_cast<size_t>(i)] = std::sqrt(acc / ws);
    }
    return out;
}

/// RBJ biquad run forward then backward (zero phase).
void zeroPhaseBiquad(std::vector<double>& v, double sr, double fc, bool highpass)
{
    const double w0 = 2.0 * kPi * fc / sr;
    const double alpha = std::sin(w0) / (2.0 * 0.70710678118654752);
    const double cw = std::cos(w0);
    const double a0 = 1.0 + alpha;
    const double b0 = (highpass ? (1.0 + cw) : (1.0 - cw)) / 2.0 / a0;
    const double b1 = (highpass ? -(1.0 + cw) : (1.0 - cw)) / a0;
    const double b2 = b0;
    const double a1 = -2.0 * cw / a0, a2 = (1.0 - alpha) / a0;
    const auto pass = [&](auto begin, auto end) {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto it = begin; it != end; ++it)
        {
            const double x = *it;
            const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            *it = y;
        }
    };
    pass(v.begin(), v.end());
    pass(v.rbegin(), v.rend());
}

/// M[i] = max(v[i - half .. i + half]) (clipped), monotonic deque, O(n).
std::vector<double> slidingMax(const std::vector<double>& v, int64_t half)
{
    const auto n = static_cast<int64_t>(v.size());
    std::vector<double> m(v.size());
    std::deque<int64_t> dq;
    int64_t next = 0;
    for (int64_t i = 0; i < n; ++i)
    {
        while (next < n && next <= i + half)
        {
            while (!dq.empty() && v[static_cast<size_t>(dq.back())] <= v[static_cast<size_t>(next)])
                dq.pop_back();
            dq.push_back(next++);
        }
        while (dq.front() < i - half)
            dq.pop_front();
        m[static_cast<size_t>(i)] = v[static_cast<size_t>(dq.front())];
    }
    return m;
}

struct Candidate
{
    int64_t pos;
    double salience; ///< normalised to the local maximum, (0, 1]
};

/// Local maxima of s (source positions [lo, hi), s indexed from spanStart), with salience normalised
/// to the sliding maximum over +/- half samples, that reach `floor` of the sliding maximum over
/// +/- floorHalf samples (floorHalf = half when omitted).
std::vector<Candidate> peaks(const std::vector<double>& s, int64_t spanStart, int64_t lo, int64_t hi, int64_t half,
                             double floor, int64_t floorHalf = -1)
{
    const auto m = slidingMax(s, half);
    const auto mf = floorHalf < 0 || floorHalf == half ? m : slidingMax(s, floorHalf);
    const auto n = static_cast<int64_t>(s.size());
    std::vector<Candidate> out;
    for (int64_t pos = lo; pos < hi; ++pos)
    {
        const int64_t i = pos - spanStart;
        const double v = s[static_cast<size_t>(i)];
        const double left = i > 0 ? s[static_cast<size_t>(i - 1)] : -HUGE_VAL;
        const double right = i + 1 < n ? s[static_cast<size_t>(i + 1)] : -HUGE_VAL;
        const double mx = m[static_cast<size_t>(i)];
        if (v > 0.0 && v > left && v >= right && mx > 0.0 && v >= floor * mf[static_cast<size_t>(i)])
            out.push_back({pos, v / mx});
    }
    return out;
}

/// Local period (samples) of a Voiced segment from the tracker: voiced frames inside the segment,
/// unvoiced ones bridged from the nearest voiced frame (earlier one on ties).
struct PeriodTrack
{
    int64_t firstPos = 0;
    int64_t hop = 1;
    std::vector<double> period; ///< per frame
    double minPeriod = 0, maxPeriod = 0;

    bool valid() const { return !period.empty(); }
    double at(int64_t pos) const
    {
        const int64_t k = (pos - firstPos + hop / 2) / hop;
        return period[static_cast<size_t>(std::clamp<int64_t>(k, 0, static_cast<int64_t>(period.size()) - 1))];
    }
};

PeriodTrack periodTrack(const PitchTrack& track, double sr, int64_t lo, int64_t hi)
{
    PeriodTrack pt;
    if (track.frames.empty() || track.hop <= 0)
        return pt;
    std::vector<double> hz;
    int64_t first = -1;
    const auto voicedHz = [](const PitchFrame& f) { return f.voiced && f.hz > 0.0f ? static_cast<double>(f.hz) : 0.0; };
    for (const auto& f : track.frames)
    {
        if (f.samplePos < lo || f.samplePos >= hi)
            continue;
        if (first < 0)
            first = f.samplePos;
        hz.push_back(voicedHz(f));
    }
    if (hz.empty()) // segment shorter than a hop: use the frame nearest its centre
    {
        const int64_t k = std::clamp<int64_t>(((lo + hi) / 2 - track.frames.front().samplePos + track.hop / 2) / track.hop, 0,
                                              static_cast<int64_t>(track.frames.size()) - 1);
        first = lo;
        hz.push_back(voicedHz(track.frames[static_cast<size_t>(k)]));
    }
    if (hz.empty() || std::all_of(hz.begin(), hz.end(), [](double h) { return h <= 0.0; }))
        return pt;
    // Bridge unvoiced frames from the nearest voiced one (earlier on ties).
    const size_t m = hz.size();
    std::vector<int64_t> prev(m, -1), next(m, -1);
    for (size_t i = 0; i < m; ++i)
        prev[i] = hz[i] > 0.0 ? static_cast<int64_t>(i) : (i > 0 ? prev[i - 1] : -1);
    for (size_t i = m; i-- > 0;)
        next[i] = hz[i] > 0.0 ? static_cast<int64_t>(i) : (i + 1 < m ? next[i + 1] : -1);
    std::vector<double> filled(m);
    for (size_t i = 0; i < m; ++i)
    {
        const int64_t a = prev[i], b = next[i];
        const auto ii = static_cast<int64_t>(i);
        const int64_t pick = a < 0 ? b : (b < 0 ? a : (ii - a <= b - ii ? a : b));
        filled[i] = hz[static_cast<size_t>(pick)];
    }
    pt.firstPos = first;
    pt.hop = track.hop;
    pt.period.resize(filled.size());
    pt.minPeriod = HUGE_VAL;
    pt.maxPeriod = 0.0;
    for (size_t i = 0; i < filled.size(); ++i)
    {
        pt.period[i] = sr / filled[i];
        pt.minPeriod = std::min(pt.minPeriod, pt.period[i]);
        pt.maxPeriod = std::max(pt.maxPeriod, pt.period[i]);
    }
    return pt;
}

/// Best path through the candidates: one mark per local period, intervals in
/// [kMinStep, kMaxStep] periods scored by squared relative deviation; longer steps and unmarked edges
/// cost kGapCost per (shortest) period. Ties keep the earlier-found path (deterministic).
std::vector<int64_t> viterbi(const std::vector<Candidate>& c, const PeriodTrack& pt, int64_t lo, int64_t hi)
{
    if (c.empty())
        return {};
    const size_t n = c.size();
    const double tRef = pt.minPeriod;
    std::vector<double> score(n);
    std::vector<int64_t> back(n, -1);
    std::vector<double> prefixGap(n);   // max over i' <= i of score[i'] + kGapCost * pos[i'] / tRef
    std::vector<int64_t> prefixArg(n);
    for (size_t j = 0; j < n; ++j)
    {
        const int64_t pj = c[j].pos;
        const double tj = pt.at(pj);
        double best = c[j].salience - kGapCost * static_cast<double>(pj - lo) / tRef;
        int64_t arg = -1;
        size_t firstNear = j; // first candidate within kMaxStep periods
        for (size_t i = j; i-- > 0;)
        {
            const double d = static_cast<double>(pj - c[i].pos);
            if (d > kMaxStep * tj)
                break;
            firstNear = i;
            if (d < kMinStep * tj)
                continue;
            const double tm = pt.at((c[i].pos + pj) / 2);
            const double dev = (d - tm) / tm;
            const double v = score[i] + c[j].salience - kStepCost * dev * dev;
            if (v > best)
            {
                best = v;
                arg = static_cast<int64_t>(i);
            }
        }
        if (firstNear > 0)
        {
            const size_t g = firstNear - 1; // every candidate up to g is a gap away
            const double v = prefixGap[g] + c[j].salience - kGapCost * static_cast<double>(pj) / tRef;
            if (v > best)
            {
                best = v;
                arg = prefixArg[g];
            }
        }
        score[j] = best;
        back[j] = arg;
        const double gv = best + kGapCost * static_cast<double>(pj) / tRef;
        if (j == 0 || gv > prefixGap[j - 1])
        {
            prefixGap[j] = gv;
            prefixArg[j] = static_cast<int64_t>(j);
        }
        else
        {
            prefixGap[j] = prefixGap[j - 1];
            prefixArg[j] = prefixArg[j - 1];
        }
    }
    size_t end = 0;
    double endScore = -HUGE_VAL;
    for (size_t j = 0; j < n; ++j)
    {
        const double v = score[j] - kGapCost * static_cast<double>(hi - c[j].pos) / tRef;
        if (v > endScore)
        {
            endScore = v;
            end = j;
        }
    }
    std::vector<int64_t> marks;
    for (int64_t j = static_cast<int64_t>(end); j >= 0; j = back[static_cast<size_t>(j)])
        marks.push_back(c[static_cast<size_t>(j)].pos);
    std::reverse(marks.begin(), marks.end());
    return marks;
}

/// Evidence that the residual envelope has one clear pulse per period, gathered per mark: the crest
/// factor (envelope at the mark / RMS of the envelope over the surrounding period) and that crest
/// relative to an ideal pulse's (an envelope-wide pulse in a period T has crest about sqrt(T / width),
/// so short periods are not penalised).
struct PulseEvidence
{
    std::vector<double> crest, clarity;

    void add(const std::vector<double>& env, int64_t spanStart, const std::vector<int64_t>& marks, const PeriodTrack& pt,
             double sr)
    {
        const double width = static_cast<double>(2 * std::max<int64_t>(1, std::llround(kEnvelopeHalfSec * sr)) + 1);
        const auto n = static_cast<int64_t>(env.size());
        for (int64_t m : marks)
        {
            const double t = pt.at(m);
            const auto half = std::max<int64_t>(1, std::llround(0.5 * t));
            const int64_t a = std::max<int64_t>(0, m - spanStart - half), b = std::min(n, m - spanStart + half);
            double e = 0.0;
            for (int64_t i = a; i < b; ++i)
                e += env[static_cast<size_t>(i)] * env[static_cast<size_t>(i)];
            const double rms = std::sqrt(e / static_cast<double>(std::max<int64_t>(1, b - a)));
            const double c = rms > 0.0 ? env[static_cast<size_t>(m - spanStart)] / rms : 0.0;
            crest.push_back(c);
            clarity.push_back(c / std::sqrt(std::max(1.0, t / width)));
        }
    }

    /// Median crest reaches kMinCrest, or (periods so short that even an ideal pulse's crest stays below
    /// that) median clarity reaches kPulseClarity: crest >= min(kMinCrest, kPulseClarity x ideal crest).
    /// Requiring both made the bar kPulseClarity x sqrt(T / width) at long periods: crest 2.6-3.3 for
    /// 100-150 Hz voices at 48 kHz, i.e. ~80 % of a noise-free impulse's, which no recorded residual
    /// reaches (any floor between the pulses caps it), so low voices fell back with clear pulses.
    bool pulsed()
    {
        if (crest.empty())
            return false;
        const auto median = [](std::vector<double>& v) {
            std::sort(v.begin(), v.end());
            return v[v.size() / 2];
        };
        medCrest = median(crest);
        medClarity = median(clarity);
        return medCrest >= kMinCrest || medClarity >= kPulseClarity;
    }
    double medCrest = 0.0, medClarity = 0.0;
};

/// Creak: the creak's own (low-rate, irregular) pulses, independent of the tracker: residual-envelope
/// peaks of at least kCreakRel of the local maximum, strongest first, at least 1 / kCreakMaxHz apart.
std::vector<int64_t> creakMarks(const std::vector<double>& s, int64_t spanStart, int64_t lo, int64_t hi, double sr)
{
    auto cands = peaks(s, spanStart, lo, hi, std::llround(kCreakHalfWindowSec * sr), kCreakRel);
    std::sort(cands.begin(), cands.end(), [&](const Candidate& a, const Candidate& b) {
        const double va = s[static_cast<size_t>(a.pos - spanStart)], vb = s[static_cast<size_t>(b.pos - spanStart)];
        return va != vb ? va > vb : a.pos < b.pos;
    });
    const auto minGap = std::llround(sr / kCreakMaxHz);
    std::set<int64_t> kept;
    for (const auto& c : cands)
    {
        const auto it = kept.lower_bound(c.pos);
        if (it != kept.end() && *it - c.pos < minGap)
            continue;
        if (it != kept.begin() && c.pos - *std::prev(it) < minGap)
            continue;
        kept.insert(c.pos);
    }
    return {kept.begin(), kept.end()};
}

/// Normalisation window one (longest) period wide: every period's strongest peak scores ~1, so a loud
/// transient cannot suppress the genuine pulses of its neighbouring periods.
int64_t normHalf(const PeriodTrack& pt) { return std::max<int64_t>(1, std::llround(0.5 * pt.maxPeriod)); }

/// Voiced segment, glottal mode: Viterbi over residual-envelope peaks.
std::vector<int64_t> residualMarks(const Span& sp, const std::vector<double>& env, const PeriodTrack& pt, int64_t lo,
                                   int64_t hi)
{
    return viterbi(peaks(env, sp.start, lo, hi, normHalf(pt), kCandidateFloor), pt, lo, hi);
}

/// Voiced segment, fallback mode (residual not pulsed): Viterbi over the peaks of the band-limited
/// fundamental, sign-normalised per run: one mark per cycle at a constant phase.
std::vector<int64_t> fundamentalMarks(const Span& sp, double sign, const PeriodTrack& pt, int64_t lo, int64_t hi, double sr)
{
    std::vector<double> y = sp.x;
    const double nyq = 0.45 * sr;
    zeroPhaseBiquad(y, sr, std::min(nyq, kLowpassFactor * sr / pt.minPeriod), false);
    zeroPhaseBiquad(y, sr, std::min(nyq, kHighpassFactor * sr / pt.maxPeriod), true);
    for (double& v : y)
        v *= sign;
    // A smooth fundamental changes amplitude slowly from cycle to cycle: a cycle far weaker than its
    // neighbours is filter ringing at an onset/offset, not a period.
    const auto floorHalf = std::max<int64_t>(1, std::llround(kFallbackFloorPeriods * pt.maxPeriod));
    return viterbi(peaks(y, sp.start, lo, hi, normHalf(pt), kFallbackFloor, floorHalf), pt, lo, hi);
}

/// Appends marks, dropping a new first mark that lands closer than kJoinFraction of a period to the
/// previous segment's last mark.
void append(std::vector<int64_t>& out, const std::vector<int64_t>& add)
{
    size_t from = 0;
    if (!out.empty() && !add.empty())
    {
        double ref = 0.0;
        if (out.size() >= 2)
            ref = static_cast<double>(out.back() - out[out.size() - 2]);
        if (add.size() >= 2)
            ref = ref > 0.0 ? std::min(ref, static_cast<double>(add[1] - add[0])) : static_cast<double>(add[1] - add[0]);
        while (from < add.size() && (add[from] <= out.back() || static_cast<double>(add[from] - out.back()) < kJoinFraction * ref))
            ++from;
    }
    out.insert(out.end(), add.begin() + static_cast<std::ptrdiff_t>(from), add.end());
}
} // namespace

PitchMarks findPitchMarks(const float* mono, size_t n, double sr, const PitchTrack& track,
                          const std::vector<Segment>& segments)
{
    return findPitchMarks(mono, n, sr, track, segments, nullptr);
}

PitchMarks findPitchMarks(const float* mono, size_t n, double sr, const PitchTrack& track,
                          const std::vector<Segment>& segments, std::vector<PitchMarkRunInfo>* runs, bool forceGlottal)
{
    PitchMarks result;
    if (!mono || n == 0 || sr <= 0.0)
        return result;
    const auto total = static_cast<int64_t>(n);
    const auto ctx = std::llround(kContextSec * sr);

    for (size_t s = 0; s < segments.size();)
    {
        if (!shiftable(segments[s].cls) || segments[s].end <= segments[s].start)
        {
            ++s;
            continue;
        }
        // Maximal run of adjacent shiftable segments [s, e).
        size_t e = s + 1;
        while (e < segments.size() && shiftable(segments[e].cls) && segments[e].start == segments[e - 1].end)
            ++e;
        const int64_t runLo = std::clamp<int64_t>(segments[s].start, 0, total);
        const int64_t runHi = std::clamp<int64_t>(segments[e - 1].end, 0, total);
        if (runHi > runLo)
        {
            Span sp;
            sp.start = std::max<int64_t>(0, runLo - ctx);
            const int64_t spanHi = std::min(total, runHi + ctx);
            sp.x.resize(static_cast<size_t>(spanHi - sp.start));
            for (size_t i = 0; i < sp.x.size(); ++i)
                sp.x[i] = static_cast<double>(mono[static_cast<size_t>(sp.start) + i]);
            computeResidual(sp, sr);

            // One polarity per run (sign of the residual's third moment), used by the fallback salience:
            // peak-vs-trough can never flip from period to period, and -x gives the same marks.
            double m3 = 0.0;
            for (int64_t pos = runLo; pos < runHi; ++pos)
            {
                const double v = sp.at(sp.residual, pos);
                m3 += v * v * v;
            }
            const double sign = m3 < 0.0 ? -1.0 : 1.0;
            // Glottal salience: the residual below kSalienceLowpassHz (zero-phase, so pulse positions do
            // not move; linear, so polarity-free after the envelope). Above ~3 kHz a recorded voice's
            // residual is aspiration, room and codec noise (and at 44.1-96 kHz that band is most of the
            // whitened spectrum), which fills the gaps between the glottal pulses and lets noise peaks
            // win the per-period maximum.
            std::vector<double> band = sp.residual;
            const double fc = std::min(kSalienceLowpassHz, 0.45 * sr);
            zeroPhaseBiquad(band, sr, fc, false);
            zeroPhaseBiquad(band, sr, fc, false);
            const std::vector<double> env = envelope(band, sr);

            // Glottal (residual) marks for every segment of the run first.
            struct Part
            {
                int64_t lo, hi;
                PeriodTrack pt; ///< valid: tracker-guided Voiced; else pulse-picked (Creak)
                std::vector<int64_t> marks;
            };
            std::vector<Part> parts;
            PulseEvidence evidence;
            for (size_t g = s; g < e; ++g)
            {
                Part part;
                part.lo = std::clamp<int64_t>(segments[g].start, 0, total);
                part.hi = std::clamp<int64_t>(segments[g].end, 0, total);
                if (part.hi <= part.lo)
                    continue;
                if (segments[g].cls == SegmentClass::Voiced)
                    part.pt = periodTrack(track, sr, part.lo, part.hi);
                if (part.pt.valid())
                {
                    part.marks = residualMarks(sp, env, part.pt, part.lo, part.hi);
                    evidence.add(env, sp.start, part.marks, part.pt, sr);
                }
                else
                {
                    part.marks = creakMarks(env, sp.start, part.lo, part.hi, sr);
                }
                parts.push_back(std::move(part));
            }
            // One marking mode per run, chosen from the evidence of all its Voiced segments together, so
            // two Voiced segments of a run never use different conventions. Creak keeps its own pulses
            // either way. (Forcing glottal marks on a non-pulsed Voiced segment next to creak was
            // tried and rejected: in breathy voice the per-period residual peak wanders by up to half
            // a period, which is far worse for PSOLA than one bounded phase step at the join.)
            const bool glottal = evidence.pulsed() || forceGlottal;
            if (runs)
                runs->push_back({runLo, runHi, glottal, !evidence.crest.empty(), evidence.medCrest, evidence.medClarity});
            for (auto& part : parts)
            {
                if (!glottal && part.pt.valid())
                    part.marks = fundamentalMarks(sp, sign, part.pt, part.lo, part.hi, sr);
                append(result.marks, part.marks);
            }
        }
        s = e;
    }
    return result;
}
} // namespace hvda
