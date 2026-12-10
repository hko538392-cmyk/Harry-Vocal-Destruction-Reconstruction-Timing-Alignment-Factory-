#include <hvda/align/Sync.h>

#include <hvda/align/DtwSpike.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/io/Wav.h>

#include "../common/Fft.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>

namespace hvda
{
namespace
{
constexpr double kHopSec = 0.005;

struct Envelope
{
    std::vector<float> v; ///< one value per hop, zero-mean / unit-variance when normalised
    int hop = 0;          ///< samples per value (at the input rate)
    double energy = 0.0;  ///< sum of squares of the raw (un-normalised) envelope
};

/// Log-compressed spectral flux on a 5 ms grid (band energies of a decimated STFT). Pure and
/// deterministic. The values are normalised to zero mean / unit variance.
Envelope fluxEnvelope(const float* x, size_t n, double sr)
{
    Envelope env;
    env.hop = std::max(1, static_cast<int>(std::lround(kHopSec * sr)));
    const int dec = std::max(1, static_cast<int>(std::lround(sr / 16000.0)));
    const double srd = sr / dec;
    int fftSize = 64;
    while (fftSize < 0.030 * srd)
        fftSize <<= 1;
    const size_t frames = n / static_cast<size_t>(env.hop);
    if (frames < 4 || n < static_cast<size_t>(fftSize * dec))
        return env;
    constexpr int kBands = 20;
    const double loHz = 100.0, hiHz = std::min(5000.0, 0.45 * srd);
    std::vector<int> edge(kBands + 1);
    for (int b = 0; b <= kBands; ++b)
        edge[static_cast<size_t>(b)] =
            std::clamp(static_cast<int>(std::lround(loHz * std::pow(hiHz / loHz, static_cast<double>(b) / kBands) / (srd / fftSize))), 1, fftSize / 2 - 1);
    for (int b = 1; b <= kBands; ++b)
        edge[static_cast<size_t>(b)] = std::max(edge[static_cast<size_t>(b)], edge[static_cast<size_t>(b - 1)] + 1);

    detail::Fft fft(fftSize);
    std::vector<double> win(static_cast<size_t>(fftSize));
    for (int i = 0; i < fftSize; ++i)
        win[static_cast<size_t>(i)] = 0.5 - 0.5 * std::cos(2.0 * detail::kFftPi * (i + 0.5) / fftSize);
    std::vector<std::complex<double>> buf(static_cast<size_t>(fftSize));
    std::vector<double> band(frames * kBands, 0.0);
    const auto sampleDec = [&](int64_t i) {
        // boxcar decimation, edges clamped
        double s = 0.0;
        for (int k = 0; k < dec; ++k)
        {
            const int64_t p = std::clamp<int64_t>(i * dec + k, 0, static_cast<int64_t>(n) - 1);
            s += static_cast<double>(x[p]);
        }
        return s / dec;
    };
    double total = 0.0;
    for (size_t f = 0; f < frames; ++f)
    {
        const int64_t centre = static_cast<int64_t>(f) * env.hop + env.hop / 2;
        const int64_t start = centre / dec - fftSize / 2;
        for (int i = 0; i < fftSize; ++i)
            buf[static_cast<size_t>(i)] = {sampleDec(start + i) * win[static_cast<size_t>(i)], 0.0};
        fft.run(buf.data(), false);
        for (int b = 0; b < kBands; ++b)
        {
            double e = 0.0;
            for (int k = edge[static_cast<size_t>(b)]; k < edge[static_cast<size_t>(b + 1)]; ++k)
                e += std::norm(buf[static_cast<size_t>(k)]);
            const double m = std::sqrt(e / std::max(1, edge[static_cast<size_t>(b + 1)] - edge[static_cast<size_t>(b)]));
            band[f * kBands + static_cast<size_t>(b)] = m;
            total += m;
        }
    }
    const double ref = total / static_cast<double>(frames * kBands);
    if (!(ref > 1.0e-9))
        return env;
    const double scale = 1.0 / (0.25 * ref);
    std::vector<double> flux(frames, 0.0);
    std::vector<double> prev(kBands, 0.0);
    for (size_t f = 0; f < frames; ++f)
    {
        double fl = 0.0;
        for (int b = 0; b < kBands; ++b)
        {
            const double l = std::log1p(band[f * kBands + static_cast<size_t>(b)] * scale);
            if (f > 0)
                fl += std::max(0.0, l - prev[static_cast<size_t>(b)]);
            prev[static_cast<size_t>(b)] = l;
        }
        flux[f] = fl;
    }
    // light smoothing (3 hops) so a 5 ms-quantised onset still correlates at half a hop
    env.v.assign(frames, 0.0f);
    for (size_t f = 0; f < frames; ++f)
    {
        const double a = f > 0 ? flux[f - 1] : flux[f], c = f + 1 < frames ? flux[f + 1] : flux[f];
        env.v[f] = static_cast<float>(0.25 * a + 0.5 * flux[f] + 0.25 * c);
    }
    double mean = 0.0;
    for (float s : env.v)
        mean += s;
    mean /= static_cast<double>(frames);
    double var = 0.0;
    for (float& s : env.v)
    {
        s = static_cast<float>(s - mean);
        var += static_cast<double>(s) * s;
    }
    env.energy = var;
    const double sd = std::sqrt(var / static_cast<double>(frames));
    if (!(sd > 1.0e-6))
    {
        env.v.clear();
        env.energy = 0.0;
        return env;
    }
    for (float& s : env.v)
        s = static_cast<float>(s / sd);
    return env;
}

/// c[lag] for lag in [lo, hi]: sum over t in [t0, t1) of a[t] * b[t - lag] (b read as 0 outside), divided
/// by sqrt(sum a^2 * sum b^2) over the same terms of the window (so values are ~correlation coefficients).
struct Corr
{
    std::vector<double> c; ///< index lag - lo
    int lo = 0;
    double ea = 0.0, eb = 0.0;
};

Corr correlate(const std::vector<float>& a, const std::vector<float>& b, int64_t t0, int64_t t1, int lo, int hi)
{
    Corr r;
    r.lo = lo;
    t0 = std::max<int64_t>(t0, 0);
    t1 = std::min<int64_t>(t1, static_cast<int64_t>(a.size()));
    r.c.assign(static_cast<size_t>(std::max(0, hi - lo + 1)), 0.0);
    if (t1 <= t0)
        return r;
    for (int64_t t = t0; t < t1; ++t)
        r.ea += static_cast<double>(a[static_cast<size_t>(t)]) * a[static_cast<size_t>(t)];
    // energy of b over the window shifted by the best-guess middle lag (the window moves little)
    const int mid = (lo + hi) / 2;
    for (int64_t t = t0; t < t1; ++t)
    {
        const int64_t u = t - mid;
        if (u >= 0 && u < static_cast<int64_t>(b.size()))
            r.eb += static_cast<double>(b[static_cast<size_t>(u)]) * b[static_cast<size_t>(u)];
    }
    for (int lag = lo; lag <= hi; ++lag)
    {
        double s = 0.0;
        const int64_t u0 = std::max<int64_t>(t0, lag), u1 = std::min<int64_t>(t1, static_cast<int64_t>(b.size()) + lag);
        for (int64_t t = u0; t < u1; ++t)
            s += static_cast<double>(a[static_cast<size_t>(t)]) * b[static_cast<size_t>(t - lag)];
        r.c[static_cast<size_t>(lag - lo)] = s;
    }
    const double d = std::sqrt(std::max(r.ea * r.eb, 1.0e-12));
    for (double& v : r.c)
        v /= d;
    return r;
}

struct Peak
{
    bool ok = false;
    double lag = 0.0; ///< sub-frame
    double rho = 0.0;
    double z = 0.0;
};

Peak findPeak(const Corr& r)
{
    Peak p;
    if (r.c.size() < 5 || r.ea < 1.0e-6 || r.eb < 1.0e-6)
        return p;
    size_t best = 0;
    for (size_t i = 1; i < r.c.size(); ++i)
        if (r.c[i] > r.c[best])
            best = i;
    double mean = 0.0, m2 = 0.0;
    size_t cnt = 0;
    for (size_t i = 0; i < r.c.size(); ++i)
    {
        if (i + 3 >= best && i <= best + 3)
            continue;
        mean += r.c[i];
        m2 += r.c[i] * r.c[i];
        ++cnt;
    }
    if (cnt < 4)
        return p;
    mean /= static_cast<double>(cnt);
    const double sd = std::sqrt(std::max(1.0e-12, m2 / static_cast<double>(cnt) - mean * mean));
    p.lag = static_cast<double>(r.lo) + static_cast<double>(best);
    if (best > 0 && best + 1 < r.c.size())
    {
        const double y0 = r.c[best - 1], y1 = r.c[best], y2 = r.c[best + 1];
        const double den = y0 - 2.0 * y1 + y2;
        if (den < -1.0e-12)
            p.lag += std::clamp(0.5 * (y0 - y2) / den, -0.5, 0.5);
    }
    p.rho = r.c[best];
    p.z = (r.c[best] - mean) / sd;
    p.ok = true;
    return p;
}

constexpr double kMinRho = 0.30, kMinZ = 9.0; // whole-file evidence needed to call two takes the same performance

std::vector<float> toMono(const float* x, size_t n)
{
    return std::vector<float>(x, x + n);
}
} // namespace

namespace
{
struct LocalOffset
{
    double centreFrames; ///< lead time (hop frames)
    double offFrames;    ///< lead = follower + off
};

/// Independent windows of ~6 s (3 s hop) over lead frames [t0, t1), each searched over lags
/// [centre - radius, centre + radius]. Only confident windows are returned (rho, z above the window
/// thresholds), in time order.
std::vector<LocalOffset> windowOffsets(const Envelope& el, const Envelope& ef, int64_t t0, int64_t t1, int centre, int radius,
                                       double minRho, double minZ, std::vector<double>* rhos = nullptr, int* totalWindows = nullptr)
{
    const int64_t win = static_cast<int64_t>(6.0 / kHopSec), hopW = static_cast<int64_t>(3.0 / kHopSec);
    std::vector<LocalOffset> out;
    for (int64_t a = t0; a < t1; a += hopW)
    {
        const int64_t b = std::min(a + win, t1);
        if (b - a < win / 2)
            break;
        if (totalWindows != nullptr)
            ++*totalWindows;
        const Corr c = correlate(el.v, ef.v, a, b, centre - radius, centre + radius);
        const Peak p = findPeak(c);
        if (!p.ok || p.rho < minRho || p.z < minZ)
            continue;
        out.push_back({0.5 * static_cast<double>(a + b), p.lag});
        if (rhos != nullptr)
            rhos->push_back(p.rho);
    }
    return out;
}

struct Coarse
{
    bool ok = false;
    std::string reason;
    double offFrames = 0.0, rho = 0.0, z = 0.0;
};

/// The envelope smeared by ~30 ms (several box passes, then re-normalised): onsets of a take that drifts
/// by tens of milliseconds inside a window still overlap, so the windows can vote on a coarse offset.
Envelope blurred(const Envelope& in)
{
    Envelope e = in;
    std::vector<float> tmp(e.v.size());
    for (int pass = 0; pass < 5; ++pass)
    {
        for (size_t i = 0; i < e.v.size(); ++i)
        {
            double s = 0.0;
            int cnt = 0;
            for (int k = -4; k <= 4; ++k)
            {
                const int64_t j = static_cast<int64_t>(i) + k;
                if (j >= 0 && j < static_cast<int64_t>(e.v.size()))
                {
                    s += e.v[static_cast<size_t>(j)];
                    ++cnt;
                }
            }
            tmp[i] = static_cast<float>(s / cnt);
        }
        e.v.swap(tmp);
    }
    double mean = 0.0;
    for (float x : e.v)
        mean += x;
    mean /= static_cast<double>(std::max<size_t>(1, e.v.size()));
    double var = 0.0;
    for (float& x : e.v)
    {
        x = static_cast<float>(x - mean);
        var += static_cast<double>(x) * x;
    }
    const double sd = std::sqrt(var / static_cast<double>(std::max<size_t>(1, e.v.size())));
    if (sd > 1.0e-9)
        for (float& x : e.v)
            x = static_cast<float>(x / sd);
    return e;
}

/// Up to `maxCount` local maxima of a window's correlation (best first), at least `minSep` lags apart.
struct Cand
{
    double lag, rho;
};
std::vector<Cand> topPeaks(const Corr& r, int maxCount, int minSep, double minRho, double minZ)
{
    std::vector<Cand> out;
    if (r.c.size() < 8 || r.ea < 1.0e-6 || r.eb < 1.0e-6)
        return out;
    double mean = 0.0, m2 = 0.0;
    for (double v : r.c)
    {
        mean += v;
        m2 += v * v;
    }
    mean /= static_cast<double>(r.c.size());
    const double sd = std::sqrt(std::max(1.0e-12, m2 / static_cast<double>(r.c.size()) - mean * mean));
    std::vector<size_t> idx;
    for (size_t i = 1; i + 1 < r.c.size(); ++i)
        if (r.c[i] >= r.c[i - 1] && r.c[i] > r.c[i + 1] && r.c[i] >= minRho && (r.c[i] - mean) / sd >= minZ)
            idx.push_back(i);
    std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return r.c[a] > r.c[b]; });
    for (size_t i : idx)
    {
        bool near = false;
        for (const Cand& c : out)
            if (std::fabs(c.lag - (static_cast<double>(r.lo) + static_cast<double>(i))) < minSep)
                near = true;
        if (near)
            continue;
        double lag = static_cast<double>(r.lo) + static_cast<double>(i);
        const double y0 = r.c[i - 1], y1 = r.c[i], y2 = r.c[i + 1], den = y0 - 2.0 * y1 + y2;
        if (den < -1.0e-12)
            lag += std::clamp(0.5 * (y0 - y2) / den, -0.5, 0.5);
        out.push_back({lag, r.c[i]});
        if (static_cast<int>(out.size()) >= maxCount)
            break;
    }
    return out;
}

/// The whole-file correlation when it is clear; for a take that drifts (a stretched double, a different
/// tempo feel) the whole-file peak smears, so independent 8 s windows vote instead: each window offers its
/// best peaks and the offset that most windows agree on (within 0.4 s, so drift inside it is tolerated)
/// wins. Unrelated takes do not vote together.
Coarse coarseOffset(const Envelope& el, const Envelope& ef, double maxOffsetSec)
{
    Coarse r;
    const int maxLag = std::max(1, static_cast<int>(maxOffsetSec / kHopSec));
    const Corr c = correlate(el.v, ef.v, 0, static_cast<int64_t>(el.v.size()), -maxLag, maxLag);
    const Peak p = findPeak(c);
    if (!p.ok)
    {
        r.reason = "could not compare the captures";
        return r;
    }
    r.rho = p.rho;
    r.z = p.z;
    if (p.rho >= kMinRho && p.z >= kMinZ)
    {
        r.ok = true;
        r.offFrames = p.lag;
        return r;
    }
    const int64_t win = static_cast<int64_t>(8.0 / kHopSec), hopW = static_cast<int64_t>(4.0 / kHopSec);
    const int64_t n = static_cast<int64_t>(el.v.size());
    const Envelope bl = blurred(el), bf = blurred(ef);
    std::vector<std::vector<Cand>> perWin;
    for (int64_t a = 0; a + win / 2 <= n; a += hopW)
    {
        const int64_t b = std::min(a + win, n);
        perWin.push_back(topPeaks(correlate(bl.v, bf.v, a, b, -maxLag, maxLag), 3, static_cast<int>(0.15 / kHopSec), 0.45, 3.0));
    }
    const int total = static_cast<int>(perWin.size());
    const double tol = 0.4 / kHopSec;
    int bestVotes = 0;
    double bestSum = 0.0;
    std::vector<double> bestLags, bestRhos;
    for (size_t w = 0; w < perWin.size(); ++w)
        for (const Cand& seed : perWin[w])
        {
            std::vector<double> lags, rhos;
            for (const auto& other : perWin)
            {
                const Cand* hit = nullptr;
                for (const Cand& c2 : other)
                    if (std::fabs(c2.lag - seed.lag) <= tol && (hit == nullptr || c2.rho > hit->rho))
                        hit = &c2;
                if (hit != nullptr)
                {
                    lags.push_back(hit->lag);
                    rhos.push_back(hit->rho);
                }
            }
            double sum = 0.0;
            for (double v : rhos)
                sum += v;
            if (static_cast<int>(lags.size()) > bestVotes || (static_cast<int>(lags.size()) == bestVotes && sum > bestSum))
            {
                bestVotes = static_cast<int>(lags.size());
                bestSum = sum;
                bestLags = lags;
                bestRhos = rhos;
            }
        }
    if (bestVotes >= 2 && static_cast<double>(bestVotes) >= 0.4 * total)
    {
        std::sort(bestLags.begin(), bestLags.end());
        std::sort(bestRhos.begin(), bestRhos.end());
        r.ok = true;
        r.offFrames = bestLags[bestLags.size() / 2];
        r.rho = bestRhos[bestRhos.size() / 2];
        return r;
    }
    r.reason = "the two captures do not look like the same performance";
    return r;
}
} // namespace

namespace
{
/// 0.1 s blocks that carry sound (within 45 dB of the capture's loudest block, and above -90 dBFS).
std::vector<char> soundingBlocks(const float* x, size_t n, double sr)
{
    const size_t blk = std::max<size_t>(1, static_cast<size_t>(0.1 * sr));
    std::vector<double> rms;
    for (size_t i = 0; i < n; i += blk)
    {
        double acc = 0.0;
        const size_t e = std::min(n, i + blk);
        for (size_t k = i; k < e; ++k)
            acc += static_cast<double>(x[k]) * static_cast<double>(x[k]);
        rms.push_back(std::sqrt(acc / static_cast<double>(e - i)));
    }
    double peak = 0.0;
    for (double v : rms)
        peak = std::max(peak, v);
    const double thr = std::max(3.2e-5, peak * 0.0056);
    std::vector<char> on(rms.size(), 0);
    for (size_t i = 0; i < rms.size(); ++i)
        on[i] = rms[i] >= thr ? 1 : 0;
    return on;
}

/// When two captures cannot be matched, say so plainly if the real cause is that they hardly ever sound
/// at the same time (the follower's sound, allowing 0.5 s of slack, mostly falls where the lead is silent).
/// Returns an empty string when the overlap looks normal.
std::string noSharedSoundReason(const float* lead, size_t leadN, const float* follower, size_t followerN, double sr)
{
    const std::vector<char> a = soundingBlocks(lead, leadN, sr), b = soundingBlocks(follower, followerN, sr);
    const int slack = 5; // blocks of 0.1 s
    size_t folOn = 0, shared = 0;
    for (size_t i = 0; i < b.size(); ++i)
    {
        if (b[i] == 0)
            continue;
        ++folOn;
        const size_t lo = i > static_cast<size_t>(slack) ? i - static_cast<size_t>(slack) : 0;
        const size_t hi = std::min(a.size(), i + static_cast<size_t>(slack) + 1);
        for (size_t k = lo; k < hi; ++k)
            if (a[k] != 0)
            {
                ++shared;
                break;
            }
    }
    if (folOn < 10 || static_cast<double>(shared) >= 0.25 * static_cast<double>(folOn))
        return {};
    const auto secs = [](size_t blocks) { return std::to_string(static_cast<int>(std::lround(static_cast<double>(blocks) * 0.1))); };
    return "the two tracks barely sound at the same time (only " + secs(shared) + " s of the other track's " + secs(folOn) +
           " s lines up with the lead). Play both tracks through the whole song, or they may be different parts";
}
} // namespace

OffsetEstimate estimateOffset(const float* lead, size_t leadN, const float* follower, size_t followerN, double sr,
                              double maxOffsetSec)
{
    OffsetEstimate out;
    if (lead == nullptr || follower == nullptr || !(sr > 0.0))
    {
        out.reason = "no audio to compare";
        return out;
    }
    if (leadN < static_cast<size_t>(0.5 * sr) || followerN < static_cast<size_t>(0.5 * sr))
    {
        out.reason = "capture too short to compare (needs at least half a second)";
        return out;
    }
    const Envelope el = fluxEnvelope(lead, leadN, sr), ef = fluxEnvelope(follower, followerN, sr);
    if (el.v.empty() || ef.v.empty())
    {
        out.reason = "no usable signal in one of the captures (silence)";
        return out;
    }
    const Coarse c = coarseOffset(el, ef, maxOffsetSec);
    out.confidence = c.rho;
    out.zscore = c.z;
    if (!c.ok)
    {
        const std::string shared = noSharedSoundReason(lead, leadN, follower, followerN, sr);
        out.reason = shared.empty() ? c.reason : shared;
        return out;
    }
    out.offsetSamples = c.offFrames * el.hop;
    out.ok = true;
    return out;
}

namespace
{
/// Piecewise-linear through the window centres; beyond the first / last window it continues with the
/// overall slope of the drift (least squares over all windows, limited to +/- 5 %), so a stretched take
/// stays on its line at the start and end of the overlap.
double offsetAt(const std::vector<LocalOffset>& d, double slope, double t)
{
    if (t <= d.front().centreFrames)
        return d.front().offFrames + slope * (t - d.front().centreFrames);
    if (t >= d.back().centreFrames)
        return d.back().offFrames + slope * (t - d.back().centreFrames);
    size_t i = 1;
    while (i < d.size() && d[i].centreFrames < t)
        ++i;
    const double u = (t - d[i - 1].centreFrames) / (d[i].centreFrames - d[i - 1].centreFrames);
    return d[i - 1].offFrames + u * (d[i].offFrames - d[i - 1].offFrames);
}

double driftSlope(const std::vector<LocalOffset>& d)
{
    if (d.size() < 3)
        return 0.0;
    double mt = 0.0, mo = 0.0;
    for (const auto& x : d)
    {
        mt += x.centreFrames;
        mo += x.offFrames;
    }
    mt /= static_cast<double>(d.size());
    mo /= static_cast<double>(d.size());
    double num = 0.0, den = 0.0;
    for (const auto& x : d)
    {
        num += (x.centreFrames - mt) * (x.offFrames - mo);
        den += (x.centreFrames - mt) * (x.centreFrames - mt);
    }
    return den > 0.0 ? std::clamp(num / den, -0.05, 0.05) : 0.0;
}

/// Correlation of the lead envelope with the follower envelope pulled through `map` (follower sample ->
/// lead sample) over [t0, t1) lead hop frames.
double warpedCorrelation(const Envelope& el, const Envelope& ef, const TimeMap& map, int64_t t0, int64_t t1)
{
    double sa = 0.0, sb = 0.0, sab = 0.0;
    for (int64_t t = t0; t < t1; ++t)
    {
        const double x = map.srcAtExact(static_cast<double>(t * el.hop)) / ef.hop;
        double b = 0.0;
        if (x >= 0.0 && x < static_cast<double>(ef.v.size() - 1))
        {
            const size_t i = static_cast<size_t>(x);
            const double u = x - static_cast<double>(i);
            b = (1.0 - u) * ef.v[i] + u * ef.v[i + 1];
        }
        const double a = el.v[static_cast<size_t>(t)];
        sa += a * a;
        sb += b * b;
        sab += a * b;
    }
    return sab / std::sqrt(std::max(sa * sb, 1.0e-12));
}
} // namespace

SyncResult alignToLead(const float* lead, size_t leadN, const float* follower, size_t followerN, double sr,
                       const SyncParams& params)
{
    SyncResult r;
    if (lead == nullptr || follower == nullptr || !(sr > 0.0))
    {
        r.reason = "no audio to align";
        return r;
    }
    if (leadN < static_cast<size_t>(params.minOverlapSec * sr) || followerN < static_cast<size_t>(params.minOverlapSec * sr))
    {
        r.reason = "capture too short to align (needs at least " + std::to_string(params.minOverlapSec).substr(0, 3) + " s)";
        return r;
    }
    const Envelope el = fluxEnvelope(lead, leadN, sr), ef = fluxEnvelope(follower, followerN, sr);
    if (el.v.empty() || ef.v.empty())
    {
        r.reason = "no usable signal in one of the captures (silence)";
        return r;
    }
    const Coarse co = coarseOffset(el, ef, params.maxOffsetSec);
    r.confidence = co.rho;
    if (!co.ok)
    {
        const std::string shared = noSharedSoundReason(lead, leadN, follower, followerN, sr);
        r.reason = shared.empty() ? co.reason : shared;
        return r;
    }
    OffsetEstimate oe;
    oe.offsetSamples = co.offFrames * el.hop;
    r.coarseOffsetSamples = oe.offsetSamples;
    const double coarseFrames = co.offFrames;
    // overlap in lead hop frames
    const int64_t leadFrames = static_cast<int64_t>(el.v.size());
    const int64_t t0 = std::max<int64_t>(0, static_cast<int64_t>(std::ceil(coarseFrames)));
    const int64_t t1 = std::min<int64_t>(leadFrames, static_cast<int64_t>(ef.v.size()) + static_cast<int64_t>(std::floor(coarseFrames)));
    if (static_cast<double>(t1 - t0) * kHopSec < params.minOverlapSec)
    {
        r.reason = "too little overlapping audio between the captures";
        return r;
    }

    std::vector<LocalOffset> drift;
    if (t1 - t0 >= static_cast<int64_t>(6.0 / kHopSec))
    {
        const int centre = static_cast<int>(std::lround(coarseFrames));
        drift = windowOffsets(el, ef, t0, t1, centre, static_cast<int>(0.8 / kHopSec), 0.2, 5.0);
        // a window that disagrees with both neighbours is a mis-pick: median of three
        std::vector<LocalOffset> sm = drift;
        for (size_t i = 1; i + 1 < drift.size(); ++i)
        {
            double v[3] = {drift[i - 1].offFrames, drift[i].offFrames, drift[i + 1].offFrames};
            std::sort(v, v + 3);
            sm[i].offFrames = v[1];
        }
        drift = std::move(sm);
    }
    if (drift.empty())
        drift.push_back({0.5 * static_cast<double>(t0 + t1), coarseFrames});

    // pre-shift the follower by the coarse offset (integer samples), then fine-align with DTW
    const int64_t cInt = std::llround(oe.offsetSamples);
    AudioBuffer guide, dub;
    guide.sampleRate = dub.sampleRate = sr;
    guide.channels = dub.channels = 1;
    guide.data.push_back(toMono(lead, leadN));
    std::vector<float> shifted;
    if (cInt >= 0)
    {
        shifted.assign(static_cast<size_t>(cInt), 0.0f);
        shifted.insert(shifted.end(), follower, follower + followerN);
    }
    else
    {
        const size_t drop = static_cast<size_t>(-cInt);
        if (drop >= followerN)
        {
            r.reason = "follower lies outside the lead";
            return r;
        }
        shifted.assign(follower + drop, follower + followerN);
    }
    dub.data.push_back(std::move(shifted));

    // drift line: anchors every ~4 s of lead time (follower sample in shifted coordinates -> lead sample)
    AlignParams ap;
    ap.toleranceMs = params.toleranceMs;
    const bool drifting = [&] {
        double lo = drift.front().offFrames, hi = lo;
        for (const auto& d : drift)
        {
            lo = std::min(lo, d.offFrames);
            hi = std::max(hi, d.offFrames);
        }
        return (hi - lo) * kHopSec > 0.012;
    }();
    const double slope = driftSlope(drift);
    TimeMap line; // follower sample -> lead sample, from the drift estimate
    {
        const int64_t step = static_cast<int64_t>(4.0 / kHopSec);
        for (int64_t t = t0; t <= t1; t += step)
        {
            const double off = offsetAt(drift, slope, static_cast<double>(t)) * el.hop; // samples
            const double xs = static_cast<double>(t * el.hop) - off;               // follower sample
            const int64_t xi = static_cast<int64_t>(std::llround(xs));
            const int64_t oi = t * el.hop;
            if (xi < 0)
                continue;
            if (!line.srcToOut.empty() && (xi <= line.srcToOut.back().first || oi < line.srcToOut.back().second))
                continue;
            line.srcToOut.emplace_back(xi, oi);
            if (drifting)
                ap.hardAnchors.emplace_back(xi + cInt, oi);
        }
        if (line.srcToOut.empty())
            line.srcToOut.emplace_back(std::max<int64_t>(0, -cInt), std::max<int64_t>(0, -cInt) + cInt);
        if (line.srcToOut.size() == 1)
            line.srcToOut.emplace_back(line.srcToOut[0].first + 1, line.srcToOut[0].second + 1);
    }

    // The drift line is what we keep unless the fine pass is better.
    TimeMap chosen = line;
    r.usedFineAlignment = false;
    {
        const PitchTrack gt = trackPitch(guide.data[0].data(), guide.data[0].size(), sr);
        const PitchTrack dt = trackPitch(dub.data[0].data(), dub.data[0].size(), sr);
        const auto gs = classifySegments(guide.data[0].data(), guide.data[0].size(), sr, gt);
        const auto ds = classifySegments(dub.data[0].data(), dub.data[0].size(), sr, dt);
        const TimeMap fine = alignDub(guide, dub, gs, ds, ap, nullptr);
        if (!fine.srcToOut.empty())
        {
            TimeMap composed; // dub-shifted coordinates -> follower coordinates
            for (const auto& k : fine.srcToOut)
            {
                const int64_t x = k.first - cInt;
                if (x < 0)
                    continue;
                if (!composed.srcToOut.empty() && (x < composed.srcToOut.back().first || k.second < composed.srcToOut.back().second))
                    continue;
                composed.srcToOut.emplace_back(x, k.second);
            }
            if (composed.srcToOut.size() >= 2)
            {
                const double rhoFine = warpedCorrelation(el, ef, composed, t0, t1);
                const double rhoLine = warpedCorrelation(el, ef, line, t0, t1);
                if (rhoFine >= rhoLine - 0.02)
                {
                    chosen = std::move(composed);
                    r.usedFineAlignment = true;
                }
            }
        }
    }

    // shift statistics over knots that lie inside the overlap
    std::vector<double> shifts;
    const int64_t xa = std::max<int64_t>(0, -cInt), xb = static_cast<int64_t>(followerN);
    for (const auto& k : chosen.srcToOut)
        if (k.first >= xa && k.first < xb && k.second >= t0 * el.hop && k.second <= t1 * el.hop)
            shifts.push_back(std::fabs(static_cast<double>(k.second - k.first)) / sr * 1000.0);
    if (shifts.empty())
        for (const auto& k : chosen.srcToOut)
            shifts.push_back(std::fabs(static_cast<double>(k.second - k.first)) / sr * 1000.0);
    std::sort(shifts.begin(), shifts.end());
    r.p90ShiftMs = shifts.empty() ? 0.0 : shifts[static_cast<size_t>(0.9 * static_cast<double>(shifts.size() - 1))];
    r.maxShiftMs = shifts.empty() ? 0.0 : shifts.back();
    r.ok = true;
    // Already in time: warping would not make the takes' timing envelopes agree better than leaving the
    // follower alone (an unchanged copy, or a double that is as tight as the DTW can tell).
    const double rhoNow = warpedCorrelation(el, ef, TimeMap{}, t0, t1);
    const double rhoAligned = warpedCorrelation(el, ef, chosen, t0, t1);
    if (rhoAligned - rhoNow < params.minImprovement)
    {
        r.alreadyInTime = true;
        return r; // identity: nothing to render
    }
    r.map = std::move(chosen);
    return r;
}

TimeMap blendWarp(const TimeMap& full, double tightness, double feel, double sr, double trendSec, double stepSec)
{
    TimeMap out;
    if (full.srcToOut.size() < 1 || !(sr > 0.0))
        return out;
    tightness = std::clamp(tightness, 0.0, 1.0);
    feel = std::clamp(feel, 0.0, 1.0);
    const int64_t x0 = full.srcToOut.front().first, x1 = full.srcToOut.back().first;
    const int64_t step = std::max<int64_t>(1, std::llround(stepSec * sr));
    std::vector<int64_t> xs;
    for (int64_t x = x0; x < x1; x += step)
        xs.push_back(x);
    xs.push_back(x1);
    std::vector<double> d(xs.size());
    for (size_t i = 0; i < xs.size(); ++i)
        d[i] = full.outAtExact(static_cast<double>(xs[i])) - static_cast<double>(xs[i]);
    const int half = std::max(1, static_cast<int>(std::lround(0.5 * trendSec / stepSec)));
    std::vector<double> w(static_cast<size_t>(2 * half + 1));
    for (int k = -half; k <= half; ++k)
        w[static_cast<size_t>(k + half)] = 0.5 + 0.5 * std::cos(detail::kFftPi * k / (half + 1));
    out.srcToOut.reserve(xs.size());
    int64_t last = std::numeric_limits<int64_t>::min();
    for (size_t i = 0; i < xs.size(); ++i)
    {
        double sw = 0.0, s = 0.0;
        for (int k = -half; k <= half; ++k)
        {
            const int64_t j = static_cast<int64_t>(i) + k;
            if (j < 0 || j >= static_cast<int64_t>(xs.size()))
                continue;
            sw += w[static_cast<size_t>(k + half)];
            s += w[static_cast<size_t>(k + half)] * d[static_cast<size_t>(j)];
        }
        const double slow = s / sw;
        const double applied = tightness * (slow + (1.0 - feel) * (d[i] - slow));
        int64_t o = xs[i] + static_cast<int64_t>(std::llround(applied));
        o = std::max(o, last); // monotone non-decreasing
        last = o;
        out.srcToOut.emplace_back(xs[i], o);
    }
    return out;
}

TimeMap taperEnds(const TimeMap& map, int64_t a, int64_t b, double sr, bool taperStart, bool taperEnd, double minTaperSec, double maxTaperSec)
{
    TimeMap out;
    if (map.srcToOut.empty() || !(sr > 0.0) || b <= a)
        return out;
    const double half = 0.5 * static_cast<double>(b - a);
    const auto lengthAt = [&](int64_t x) {
        const double d = std::fabs(map.outAtExact(static_cast<double>(x)) - static_cast<double>(x)) / sr;
        const double sec = std::min(maxTaperSec, std::max(minTaperSec, 4.0 * d));
        return std::max(1.0, std::min(sec * sr, half));
    };
    const double ta = taperStart ? lengthAt(a) : 0.0, tb = taperEnd ? lengthAt(b) : 0.0;
    const auto ramp = [](double u) { return u <= 0.0 ? 0.0 : u >= 1.0 ? 1.0 : 0.5 - 0.5 * std::cos(detail::kFftPi * u); };
    out.srcToOut.reserve(map.srcToOut.size());
    int64_t last = std::numeric_limits<int64_t>::min();
    for (const auto& k : map.srcToOut)
    {
        const double x = static_cast<double>(k.first);
        double w = 1.0;
        if (taperStart)
            w *= ramp((x - static_cast<double>(a)) / ta);
        if (taperEnd)
            w *= ramp((static_cast<double>(b) - x) / tb);
        int64_t o = k.first + static_cast<int64_t>(std::llround(static_cast<double>(k.second - k.first) * w));
        o = std::max(o, last);
        last = o;
        out.srcToOut.emplace_back(k.first, o);
    }
    return out;
}
} // namespace hvda
