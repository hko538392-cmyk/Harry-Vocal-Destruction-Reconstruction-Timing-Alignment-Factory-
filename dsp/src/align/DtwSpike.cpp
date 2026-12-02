#include <hvda/align/DtwSpike.h>

#include <hvda/analysis/PitchTrack.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <vector>

namespace hvda
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

// --- Features -----------------------------------------------------------------------------------
constexpr double kHopSec = 0.010;    ///< DTW frame hop
constexpr double kWindowSec = 0.025; ///< MFCC analysis window (Hann)
constexpr int kNumMfcc = 13;
constexpr int kNumMel = 26;
constexpr double kMelLoHz = 60.0;
constexpr double kMelHiHz = 8000.0;
constexpr double kLogFloorRel = 1e-8; ///< log-mel floor: 80 dB below the take's loudest band energy
/// Frame distance = mean squared CMVN-MFCC difference + these weights x squared differences of
/// voicing fraction [0, 1], onset strength [0, 1] and (when both frames are voiced) log-f0 in octaves
/// relative to the take's median x kF0Scale.
constexpr double kWeightVoicing = 1.0;
constexpr double kWeightOnset = 1.0;
constexpr double kWeightF0 = 1.0;
constexpr double kF0Scale = 4.0;

// --- Alignment ----------------------------------------------------------------------------------
constexpr double kMaxGlobalOffsetSec = 0.5; ///< coarse cross-correlation search range
constexpr double kSnapRadiusSec = 0.030;    ///< guide onsets this close to the path's estimate are snapped to
constexpr double kInteriorKnotSec = 0.020;  ///< knot spacing inside shiftable runs
constexpr int kPathSmoothFrames = 3;        ///< +/- frames of moving average on the path offset
/// Inside a shiftable run the path's deviation from the straight line between the run's fixed points is
/// shrunk by this much (soft threshold): the 10 ms path wobbles inside steady vowels, and aligned
/// material must not be warped by that quantisation noise.
constexpr double kInteriorDeadbandSec = kHopSec;
/// No interior knots this close to a run's fixed points: there the smoothed path still carries the
/// neighbouring material's offset (+/- kPathSmoothFrames), and the snapped boundary is authoritative.
constexpr double kInteriorEdgeSec = 0.040;
constexpr double kMinSlope = 0.5;           ///< warp slope limits inside shiftable runs
constexpr double kMaxSlope = 2.0;

/// Added to every non-diagonal DTW step: inside a steady vowel neighbouring frames are near-identical,
/// so without it the path drifts freely along the vowel (spurious interior warp).
constexpr double kStepPenalty = 0.1;

constexpr double kInf = std::numeric_limits<double>::infinity();

bool isShiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

// Radix-2 complex FFT (same algorithm as PitchTrack.cpp's private one; spike-local copy).
class Fft
{
public:
    explicit Fft(int size) : n_(size), rev_(static_cast<size_t>(size)), tw_(static_cast<size_t>(size / 2))
    {
        int bits = 0;
        while ((1 << bits) < n_)
            ++bits;
        for (int i = 0; i < n_; ++i)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                r |= ((i >> b) & 1) << (bits - 1 - b);
            rev_[static_cast<size_t>(i)] = r;
        }
        for (int k = 0; k < n_ / 2; ++k)
            tw_[static_cast<size_t>(k)] = std::polar(1.0, -2.0 * kPi * k / n_);
    }

    void run(std::complex<double>* x) const
    {
        for (int i = 0; i < n_; ++i)
        {
            const int r = rev_[static_cast<size_t>(i)];
            if (r > i)
                std::swap(x[i], x[r]);
        }
        for (int len = 2; len <= n_; len <<= 1)
        {
            const int half = len / 2, step = n_ / len;
            for (int s = 0; s < n_; s += len)
                for (int k = 0; k < half; ++k)
                {
                    const std::complex<double> a = x[s + k];
                    const std::complex<double> b = x[s + k + half] * tw_[static_cast<size_t>(k * step)];
                    x[s + k] = a + b;
                    x[s + k + half] = a - b;
                }
        }
    }

private:
    int n_;
    std::vector<int> rev_;
    std::vector<std::complex<double>> tw_;
};

std::vector<float> toMono(const AudioBuffer& b)
{
    if (b.data.empty())
        return {};
    if (b.data.size() == 1)
        return b.data[0];
    std::vector<float> m(b.frames(), 0.0f);
    for (const auto& ch : b.data)
        for (size_t i = 0; i < m.size(); ++i)
            m[i] += ch[i];
    const float g = 1.0f / static_cast<float>(b.data.size());
    for (float& s : m)
        s *= g;
    return m;
}

struct Features
{
    int64_t frames = 0;
    std::vector<double> mfcc; ///< frames x kNumMfcc, mean/variance normalised per take
    std::vector<double> voicing, onset, logF0;
};

double hzToMel(double hz) { return 2595.0 * std::log10(1.0 + hz / 700.0); }
double melToHz(double mel) { return 700.0 * (std::pow(10.0, mel / 2595.0) - 1.0); }

Features computeFeatures(const std::vector<float>& x, double sr, int64_t hop, const std::vector<Segment>& segs)
{
    Features f;
    const int64_t n = static_cast<int64_t>(x.size());
    f.frames = (n + hop - 1) / hop;
    const auto F = static_cast<size_t>(f.frames);
    if (F == 0)
        return f;

    // Log-mel band energies per frame (window centred on the frame centre, zero outside the data).
    const int W = static_cast<int>(std::lround(kWindowSec * sr));
    int nfft = 1;
    while (nfft < W)
        nfft <<= 1;
    const Fft fft(nfft);
    std::vector<double> win(static_cast<size_t>(W));
    for (int k = 0; k < W; ++k)
        win[static_cast<size_t>(k)] = 0.5 - 0.5 * std::cos(2.0 * kPi * k / W);
    const int bins = nfft / 2 + 1;
    const double melLo = hzToMel(kMelLoHz), melHi = hzToMel(std::min(kMelHiHz, 0.5 * sr));
    std::vector<double> edge(kNumMel + 2);
    for (int m = 0; m < kNumMel + 2; ++m)
        edge[static_cast<size_t>(m)] = melToHz(melLo + (melHi - melLo) * m / (kNumMel + 1));
    std::vector<double> fb(static_cast<size_t>(kNumMel * bins), 0.0);
    for (int m = 0; m < kNumMel; ++m)
        for (int k = 0; k < bins; ++k)
        {
            const double hz = k * sr / nfft;
            const double l = edge[static_cast<size_t>(m)], c = edge[static_cast<size_t>(m + 1)], r = edge[static_cast<size_t>(m + 2)];
            double w = 0.0;
            if (hz > l && hz <= c)
                w = (hz - l) / (c - l);
            else if (hz > c && hz < r)
                w = (r - hz) / (r - c);
            fb[static_cast<size_t>(m * bins + k)] = w;
        }
    std::vector<double> band(F * kNumMel, 0.0);
    std::vector<std::complex<double>> buf(static_cast<size_t>(nfft));
    std::vector<double> pw(static_cast<size_t>(bins));
    double maxE = 0.0;
    for (size_t fr = 0; fr < F; ++fr)
    {
        const int64_t start = static_cast<int64_t>(fr) * hop + hop / 2 - W / 2;
        std::fill(buf.begin(), buf.end(), std::complex<double>(0.0, 0.0));
        for (int k = 0; k < W; ++k)
        {
            const int64_t s = start + k;
            if (s >= 0 && s < n)
                buf[static_cast<size_t>(k)] = x[static_cast<size_t>(s)] * win[static_cast<size_t>(k)];
        }
        fft.run(buf.data());
        for (int k = 0; k < bins; ++k)
            pw[static_cast<size_t>(k)] = std::norm(buf[static_cast<size_t>(k)]);
        for (int m = 0; m < kNumMel; ++m)
        {
            double e = 0.0;
            for (int k = 0; k < bins; ++k)
                e += fb[static_cast<size_t>(m * bins + k)] * pw[static_cast<size_t>(k)];
            band[fr * kNumMel + static_cast<size_t>(m)] = e;
            maxE = std::max(maxE, e);
        }
    }
    const double floorE = maxE * kLogFloorRel + 1e-30;
    for (double& e : band)
        e = std::log(e + floorE);

    // MFCC (DCT-II of the log-mel bands), then per-take mean/variance normalisation.
    f.mfcc.assign(F * kNumMfcc, 0.0);
    for (size_t fr = 0; fr < F; ++fr)
        for (int c = 0; c < kNumMfcc; ++c)
        {
            double s = 0.0;
            for (int m = 0; m < kNumMel; ++m)
                s += band[fr * kNumMel + static_cast<size_t>(m)] * std::cos(kPi * c * (m + 0.5) / kNumMel);
            f.mfcc[fr * kNumMfcc + static_cast<size_t>(c)] = s;
        }
    for (int c = 0; c < kNumMfcc; ++c)
    {
        double mean = 0.0, sq = 0.0;
        for (size_t fr = 0; fr < F; ++fr)
            mean += f.mfcc[fr * kNumMfcc + static_cast<size_t>(c)];
        mean /= static_cast<double>(F);
        for (size_t fr = 0; fr < F; ++fr)
        {
            const double d = f.mfcc[fr * kNumMfcc + static_cast<size_t>(c)] - mean;
            sq += d * d;
        }
        const double sd = std::max(std::sqrt(sq / static_cast<double>(F)), 1e-6);
        for (size_t fr = 0; fr < F; ++fr)
            f.mfcc[fr * kNumMfcc + static_cast<size_t>(c)] = (f.mfcc[fr * kNumMfcc + static_cast<size_t>(c)] - mean) / sd;
    }

    // Onset strength: half-wave rectified log-mel flux, normalised to the take's maximum.
    f.onset.assign(F, 0.0);
    double maxFlux = 0.0;
    for (size_t fr = 1; fr < F; ++fr)
    {
        double s = 0.0;
        for (int m = 0; m < kNumMel; ++m)
            s += std::max(0.0, band[fr * kNumMel + static_cast<size_t>(m)] - band[(fr - 1) * kNumMel + static_cast<size_t>(m)]);
        f.onset[fr] = s / kNumMel;
        maxFlux = std::max(maxFlux, f.onset[fr]);
    }
    if (maxFlux > 0.0)
        for (double& o : f.onset)
            o /= maxFlux;

    // Voicing: fraction of each frame covered by Voiced/Creak segments.
    f.voicing.assign(F, 0.0);
    for (const auto& s : segs)
    {
        if (!isShiftable(s.cls))
            continue;
        for (int64_t fr = std::max<int64_t>(0, s.start / hop); fr <= std::min<int64_t>(f.frames - 1, (s.end - 1) / hop); ++fr)
        {
            const int64_t a = std::max(s.start, fr * hop), b = std::min(s.end, (fr + 1) * hop);
            if (b > a)
                f.voicing[static_cast<size_t>(fr)] += static_cast<double>(b - a) / static_cast<double>(hop);
        }
    }

    // log-f0 in octaves relative to the take's median voiced f0 (0 when unvoiced).
    f.logF0.assign(F, 0.0);
    const PitchTrack track = trackPitch(x.data(), x.size(), sr);
    std::vector<double> voiced;
    for (size_t fr = 0; fr < F; ++fr)
    {
        const float hz = track.hzAt(static_cast<int64_t>(fr) * hop + hop / 2);
        if (f.voicing[fr] >= 0.5 && hz > 0.0f)
        {
            f.logF0[fr] = std::log2(static_cast<double>(hz));
            voiced.push_back(f.logF0[fr]);
        }
    }
    if (!voiced.empty())
    {
        std::nth_element(voiced.begin(), voiced.begin() + static_cast<std::ptrdiff_t>(voiced.size() / 2), voiced.end());
        const double med = voiced[voiced.size() / 2];
        for (size_t fr = 0; fr < F; ++fr)
            if (f.logF0[fr] != 0.0)
                f.logF0[fr] -= med;
    }
    return f;
}

double frameDistance(const Features& d, size_t i, const Features& g, size_t j)
{
    double s = 0.0;
    for (size_t c = 0; c < static_cast<size_t>(kNumMfcc); ++c)
    {
        const double e = d.mfcc[i * kNumMfcc + c] - g.mfcc[j * kNumMfcc + c];
        s += e * e;
    }
    s /= kNumMfcc;
    const double dv = d.voicing[i] - g.voicing[j];
    const double dor = d.onset[i] - g.onset[j];
    s += kWeightVoicing * dv * dv + kWeightOnset * dor * dor;
    if (d.voicing[i] >= 0.5 && g.voicing[j] >= 0.5)
    {
        const double df = kF0Scale * (d.logF0[i] - g.logF0[j]);
        s += kWeightF0 * df * df;
    }
    return s;
}

/// Voiced indicator on a step-sample grid.
std::vector<uint8_t> voicedGrid(const std::vector<Segment>& segs, int64_t n, int64_t step)
{
    std::vector<uint8_t> v(static_cast<size_t>((n + step - 1) / step), 0);
    for (const auto& s : segs)
        if (isShiftable(s.cls))
            for (int64_t k = (s.start + step - 1) / step; k * step < s.end && k < static_cast<int64_t>(v.size()); ++k)
                v[static_cast<size_t>(k)] = 1;
    return v;
}

/// Coarse dub -> guide offset (samples): the lag (1 ms grid, +/- kMaxGlobalOffsetSec) maximising the
/// overlap of the two voiced indicators; ties go to the smallest |lag|, no voiced overlap gives 0.
int64_t estimateGlobalOffset(const std::vector<Segment>& gSeg, int64_t nG, const std::vector<Segment>& dSeg, int64_t nD,
                             double sr)
{
    const int64_t step = std::max<int64_t>(1, std::llround(0.001 * sr));
    const auto vg = voicedGrid(gSeg, nG, step);
    const auto vd = voicedGrid(dSeg, nD, step);
    std::vector<int64_t> dOn;
    for (size_t k = 0; k < vd.size(); ++k)
        if (vd[k])
            dOn.push_back(static_cast<int64_t>(k));
    const int64_t maxLag = std::llround(kMaxGlobalOffsetSec * sr / static_cast<double>(step));
    int64_t best = 0, bestLag = 0;
    for (int64_t lag = -maxLag; lag <= maxLag; ++lag)
    {
        int64_t s = 0;
        for (int64_t k : dOn)
        {
            const int64_t j = k + lag;
            if (j >= 0 && j < static_cast<int64_t>(vg.size()))
                s += vg[static_cast<size_t>(j)];
        }
        if (s > best || (s == best && std::llabs(lag) < std::llabs(bestLag)))
        {
            best = s;
            bestLag = lag;
        }
    }
    return bestLag * step;
}

struct Run
{
    int64_t a, b;
    bool shift;
};

std::vector<Run> runsOf(const std::vector<Segment>& segs)
{
    std::vector<Run> r;
    for (const auto& s : segs)
    {
        const bool sh = isShiftable(s.cls);
        if (!r.empty() && r.back().shift == sh && r.back().b == s.start)
            r.back().b = s.end;
        else
            r.push_back({s.start, s.end, sh});
    }
    return r;
}

/// Reference line offset (samples): the global offset, or the line through the hard anchors' offsets
/// (held constant beyond the first/last anchor).
struct Reference
{
    double global = 0.0;
    std::vector<std::pair<int64_t, int64_t>> anchors; ///< sorted by dub position

    double at(double x) const
    {
        if (anchors.empty())
            return global;
        auto off = [](const std::pair<int64_t, int64_t>& a) { return static_cast<double>(a.second - a.first); };
        if (x <= static_cast<double>(anchors.front().first))
            return off(anchors.front());
        if (x >= static_cast<double>(anchors.back().first))
            return off(anchors.back());
        for (size_t k = 1; k < anchors.size(); ++k)
            if (x <= static_cast<double>(anchors[k].first))
            {
                const double x0 = static_cast<double>(anchors[k - 1].first), x1 = static_cast<double>(anchors[k].first);
                return x1 > x0 ? off(anchors[k - 1]) + (x - x0) * (off(anchors[k]) - off(anchors[k - 1])) / (x1 - x0)
                               : off(anchors[k]);
            }
        return off(anchors.back());
    }
};

/// Banded DTW. Returns the path's offset (samples) per dub frame, moving-average smoothed; frames the
/// path does not reach take the nearest reached frame's offset (the reference when there is no path).
std::vector<double> dtwPathOffset(const Features& d, const Features& g, int64_t hop, int r, const Reference& ref,
                                  int64_t& cells)
{
    const int64_t N = d.frames, M = g.frames;
    std::vector<double> rowOff(static_cast<size_t>(N), std::numeric_limits<double>::quiet_NaN());
    cells = 0;
    if (N == 0 || M == 0)
    {
        for (int64_t i = 0; i < N; ++i)
            rowOff[static_cast<size_t>(i)] = ref.at(static_cast<double>(i * hop + hop / 2));
        return rowOff;
    }
    const int64_t width = 2 * r + 1;
    std::vector<int64_t> lo(static_cast<size_t>(N));
    std::vector<int64_t> forced(static_cast<size_t>(N), -1); // anchor rows: the only allowed column
    for (int64_t i = 0; i < N; ++i)
        lo[static_cast<size_t>(i)] =
            std::llround(static_cast<double>(i) + ref.at(static_cast<double>(i * hop + hop / 2)) / static_cast<double>(hop)) - r;
    for (const auto& a : ref.anchors)
    {
        const int64_t i = a.first / hop, j = a.second / hop;
        if (i >= 0 && i < N && j >= lo[static_cast<size_t>(i)] && j < lo[static_cast<size_t>(i)] + width)
            forced[static_cast<size_t>(i)] = j;
    }
    int64_t firstForced = N;
    for (int64_t i = 0; i < N && firstForced == N; ++i)
        if (forced[static_cast<size_t>(i)] >= 0)
            firstForced = i;
    std::vector<double> D(static_cast<size_t>(N * width), kInf);
    std::vector<uint8_t> back(static_cast<size_t>(N * width), 3); // 0 diag, 1 vertical, 2 horizontal, 3 start
    auto cell = [&](int64_t i, int64_t j) -> double {
        if (i < 0)
            return kInf;
        const int64_t k = j - lo[static_cast<size_t>(i)];
        return (k >= 0 && k < width) ? D[static_cast<size_t>(i * width + k)] : kInf;
    };
    int64_t first = -1, last = -1;
    for (int64_t i = 0; i < N; ++i)
    {
        const int64_t jl = std::max<int64_t>(0, lo[static_cast<size_t>(i)]);
        const int64_t jh = std::min<int64_t>(M - 1, lo[static_cast<size_t>(i)] + width - 1);
        if (jl > jh)
            continue;
        if (first < 0)
            first = i;
        last = i;
        for (int64_t j = jl; j <= jh; ++j)
        {
            ++cells;
            if (forced[static_cast<size_t>(i)] >= 0 && j != forced[static_cast<size_t>(i)])
                continue;
            const double c = frameDistance(d, static_cast<size_t>(i), g, static_cast<size_t>(j));
            double best = kInf;
            uint8_t mv = 3;
            const double diag = cell(i - 1, j - 1) + 2.0 * c;
            const double vert = cell(i - 1, j) + c + kStepPenalty;
            const double horz = cell(i, j - 1) + c + kStepPenalty;
            if (diag < best) { best = diag; mv = 0; }
            if (vert < best) { best = vert; mv = 1; }
            if (horz < best) { best = horz; mv = 2; }
            // Open begin: anywhere in the first row, or at the guide's first frame (the dub starts
            // earlier), but never after an anchor row (the path must pass through every anchor).
            if (i == first || (j == 0 && i <= firstForced))
                if (c < best) { best = c; mv = 3; }
            const size_t idx = static_cast<size_t>(i * width + (j - lo[static_cast<size_t>(i)]));
            D[idx] = best;
            back[idx] = mv;
        }
    }
    if (first >= 0)
    {
        // Open end: best cell of the last row (ties: nearest the reference line).
        int64_t bj = -1;
        double bv = kInf;
        const int64_t centre = lo[static_cast<size_t>(last)] + r;
        for (int64_t j = std::max<int64_t>(0, lo[static_cast<size_t>(last)]); j <= std::min<int64_t>(M - 1, lo[static_cast<size_t>(last)] + width - 1); ++j)
        {
            const double v = cell(last, j);
            if (v < bv || (v == bv && bj >= 0 && std::llabs(j - centre) < std::llabs(bj - centre)))
            {
                bv = v;
                bj = j;
            }
        }
        std::vector<double> sum(static_cast<size_t>(N), 0.0);
        std::vector<int> cnt(static_cast<size_t>(N), 0);
        int64_t i = last, j = bj;
        while (bj >= 0)
        {
            sum[static_cast<size_t>(i)] += static_cast<double>(j);
            ++cnt[static_cast<size_t>(i)];
            const uint8_t mv = back[static_cast<size_t>(i * width + (j - lo[static_cast<size_t>(i)]))];
            if (mv == 3)
                break;
            if (mv == 0) { --i; --j; }
            else if (mv == 1) { --i; }
            else { --j; }
        }
        for (int64_t k = 0; k < N; ++k)
            if (cnt[static_cast<size_t>(k)])
                rowOff[static_cast<size_t>(k)] = (sum[static_cast<size_t>(k)] / cnt[static_cast<size_t>(k)] - static_cast<double>(k)) * static_cast<double>(hop);
    }
    // Fill unreached rows from the nearest reached row (or the reference), then smooth.
    int64_t firstValid = -1;
    for (int64_t k = 0; k < N && firstValid < 0; ++k)
        if (!std::isnan(rowOff[static_cast<size_t>(k)]))
            firstValid = k;
    if (firstValid < 0)
    {
        for (int64_t k = 0; k < N; ++k)
            rowOff[static_cast<size_t>(k)] = ref.at(static_cast<double>(k * hop + hop / 2));
        return rowOff;
    }
    for (int64_t k = 0; k < firstValid; ++k)
        rowOff[static_cast<size_t>(k)] = rowOff[static_cast<size_t>(firstValid)];
    for (int64_t k = firstValid + 1; k < N; ++k)
        if (std::isnan(rowOff[static_cast<size_t>(k)]))
            rowOff[static_cast<size_t>(k)] = rowOff[static_cast<size_t>(k - 1)];
    std::vector<double> sm(static_cast<size_t>(N));
    for (int64_t k = 0; k < N; ++k)
    {
        double s = 0.0;
        int c = 0;
        for (int64_t q = std::max<int64_t>(0, k - kPathSmoothFrames); q <= std::min<int64_t>(N - 1, k + kPathSmoothFrames); ++q)
        {
            s += rowOff[static_cast<size_t>(q)];
            ++c;
        }
        sm[static_cast<size_t>(k)] = s / c;
    }
    return sm;
}
} // namespace

TimeMap alignDub(const AudioBuffer& guide, const AudioBuffer& dub, const std::vector<Segment>& guideSeg,
                 const std::vector<Segment>& dubSeg, const AlignParams& params, AlignStats* stats)
{
    const double sr = dub.sampleRate;
    const int64_t hop = std::max<int64_t>(1, std::llround(kHopSec * sr));
    const int64_t tolS = std::llround(params.toleranceMs * 0.001 * sr);
    const int r = std::max(1, static_cast<int>(std::ceil(static_cast<double>(tolS) / static_cast<double>(hop))));
    const auto gx = toMono(guide);
    const auto dx = toMono(dub);

    Reference ref;
    const int64_t global = estimateGlobalOffset(guideSeg, static_cast<int64_t>(gx.size()), dubSeg, static_cast<int64_t>(dx.size()), sr);
    ref.global = static_cast<double>(global);
    ref.anchors = params.hardAnchors;
    std::sort(ref.anchors.begin(), ref.anchors.end());

    const Features gf = computeFeatures(gx, sr, hop, guideSeg);
    const Features df = computeFeatures(dx, sr, hop, dubSeg);
    int64_t cells = 0;
    const std::vector<double> pathOff = dtwPathOffset(df, gf, hop, r, ref, cells);
    auto pathAt = [&](int64_t x) {
        if (pathOff.empty())
            return ref.at(static_cast<double>(x));
        const double fi = static_cast<double>(x) / static_cast<double>(hop) - 0.5;
        const double c = std::clamp(fi, 0.0, static_cast<double>(pathOff.size() - 1));
        const auto i0 = static_cast<size_t>(std::floor(c));
        const size_t i1 = std::min(i0 + 1, pathOff.size() - 1);
        const double t = c - static_cast<double>(i0);
        return pathOff[i0] * (1.0 - t) + pathOff[i1] * t;
    };
    auto clampTol = [&](int64_t x, double off) {
        const double rf = ref.at(static_cast<double>(x));
        return std::llround(std::clamp(off, rf - static_cast<double>(tolS), rf + static_cast<double>(tolS)));
    };

    AlignStats st;
    st.dubFrames = df.frames;
    st.guideFrames = gf.frames;
    st.bandFrames = r;
    st.cellsVisited = cells;
    st.globalOffset = global;

    const auto runs = runsOf(dubSeg);
    const auto gRuns = runsOf(guideSeg);
    std::vector<int64_t> gOnsets, gEnds;
    for (size_t k = 0; k < gRuns.size(); ++k)
    {
        if (gRuns[k].shift && k > 0 && !gRuns[k - 1].shift)
            gOnsets.push_back(gRuns[k].a);
        if (gRuns[k].shift && k + 1 < gRuns.size() && !gRuns[k + 1].shift)
            gEnds.push_back(gRuns[k].b);
    }
    // Snap dub boundary x to the nearest guide boundary of the same kind near the path's estimate and
    // inside the tolerance; else take the path's (clamped) offset.
    auto snap = [&](int64_t x, const std::vector<int64_t>& cands, int64_t& lastG, bool& snapped) {
        const double est = static_cast<double>(x) + pathAt(x);
        const double rf = ref.at(static_cast<double>(x));
        int64_t best = -1;
        double bestD = kInf;
        for (int64_t gpos : cands)
        {
            const double dist = std::fabs(static_cast<double>(gpos) - est);
            if (gpos <= lastG || dist > kSnapRadiusSec * sr || std::fabs(static_cast<double>(gpos - x) - rf) > static_cast<double>(tolS))
                continue;
            if (dist < bestD)
            {
                bestD = dist;
                best = gpos;
            }
        }
        snapped = best >= 0;
        if (snapped)
        {
            lastG = best;
            return best - x;
        }
        return clampTol(x, pathAt(x));
    };

    // Offsets of the rigid runs (slope 1 across each).
    std::vector<int64_t> off(runs.size(), 0);
    std::vector<bool> anchored(runs.size(), false);
    int64_t lastOn = std::numeric_limits<int64_t>::min(), lastEnd = std::numeric_limits<int64_t>::min();
    for (size_t k = 0; k < runs.size(); ++k)
    {
        if (runs[k].shift)
            continue;
        const Run& R = runs[k];
        const auto an = std::find_if(ref.anchors.begin(), ref.anchors.end(),
                                     [&](const std::pair<int64_t, int64_t>& a) { return a.first >= R.a && a.first <= R.b; });
        bool snapped = false;
        if (an != ref.anchors.end())
        {
            off[k] = an->second - an->first;
            anchored[k] = true;
        }
        else if (k + 1 < runs.size())
        {
            off[k] = snap(R.b, gOnsets, lastOn, snapped);
            ++(snapped ? st.onsetsSnapped : st.onsetsUnsnapped);
        }
        else if (k > 0)
            off[k] = snap(R.a, gEnds, lastEnd, snapped);
        else
            off[k] = std::llround(ref.at(static_cast<double>(R.a)));
        // Keep the shiftable run before this one within the slope limits.
        if (k >= 2 && !anchored[k])
        {
            const double len = static_cast<double>(runs[k - 1].b - runs[k - 1].a);
            const double o1 = static_cast<double>(off[k - 2]);
            off[k] = std::llround(std::clamp(static_cast<double>(off[k]), o1 - (1.0 - kMinSlope) * len, o1 + (kMaxSlope - 1.0) * len));
        }
    }

    TimeMap map;
    auto push = [&](int64_t x, int64_t o) {
        if (!map.srcToOut.empty() && map.srcToOut.back().first >= x)
            return;
        map.srcToOut.emplace_back(x, x + o);
    };
    if (runs.empty())
    {
        push(0, std::llround(ref.at(0.0)));
        if (stats)
            *stats = st;
        return map;
    }
    for (size_t k = 0; k < runs.size(); ++k)
    {
        const Run& R = runs[k];
        if (!R.shift)
        {
            push(R.a, off[k]);
            push(R.b, off[k]);
            continue;
        }
        // Shiftable run: fixed points at its ends (the neighbouring rigid offsets) and at hard anchors,
        // interior knots following the path, clamped to the tolerance and to the slope envelope.
        std::vector<std::pair<int64_t, int64_t>> fixed;
        fixed.emplace_back(R.a, k > 0 ? off[k - 1] : clampTol(R.a, pathAt(R.a)));
        for (const auto& a : ref.anchors)
            if (a.first > R.a && a.first < R.b)
                fixed.emplace_back(a.first, a.second - a.first);
        fixed.emplace_back(R.b, k + 1 < runs.size() ? off[k + 1] : clampTol(R.b, pathAt(R.b)));
        const auto step = static_cast<int64_t>(std::llround(kInteriorKnotSec * sr));
        for (size_t q = 0; q + 1 < fixed.size(); ++q)
        {
            const auto [x0, o0] = fixed[q];
            const auto [x1, o1] = fixed[q + 1];
            push(x0, o0);
            double xp = static_cast<double>(x0), op = static_cast<double>(o0);
            const auto edge = static_cast<int64_t>(std::llround(kInteriorEdgeSec * sr));
            for (int64_t x = x0 + edge; x + edge <= x1; x += step)
            {
                const double xd = static_cast<double>(x);
                const double lo = std::max(op - (1.0 - kMinSlope) * (xd - xp), static_cast<double>(o1) - (kMaxSlope - 1.0) * (static_cast<double>(x1) - xd));
                const double hi = std::min(op + (kMaxSlope - 1.0) * (xd - xp), static_cast<double>(o1) + (1.0 - kMinSlope) * (static_cast<double>(x1) - xd));
                const double lin = static_cast<double>(o0) + (xd - static_cast<double>(x0)) * static_cast<double>(o1 - o0) /
                                                               static_cast<double>(x1 - x0);
                const double dev = pathAt(x) - lin;
                const double shrunk = std::copysign(std::max(0.0, std::fabs(dev) - kInteriorDeadbandSec * sr), dev);
                const int64_t o = std::llround(std::clamp(static_cast<double>(clampTol(x, lin + shrunk)), lo, hi));
                push(x, o);
                xp = xd;
                op = static_cast<double>(o);
            }
            push(x1, o1);
        }
    }
    if (stats)
        *stats = st;
    return map;
}
} // namespace hvda
