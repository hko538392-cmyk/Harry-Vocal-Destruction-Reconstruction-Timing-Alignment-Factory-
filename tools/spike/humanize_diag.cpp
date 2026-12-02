// Humanize diagnostics (task 6.9): does the processed output keep a real vocal's micro-structure?
// Renders each preview take at +/-200 c and in correct mode (production chain: GrainEngine then
// FormantCorrector) and measures the output against its original over Voiced segments:
//   micro-pitch (cents error after removing the intended shift, jitter, vibrato, drift),
//   amplitude micro-structure (shimmer, 2-20 ms envelope correlation),
//   aperiodicity per band (0-2 / 2-5 / 5-10 kHz), pulse sharpness (HF crest), spectral-flux spikes,
//   correct-mode transitions and short notes.
// Isolation variants toggle one suspected cause at a time (engine debug options / map variants).
// Offline tool; allocation and I/O are fine here. Writes only under tools/spike/out/<out>/.
#include <hvda/analysis/CrudeNotes.h>
#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/Formant.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Humanize.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <signalsmith-stretch/signalsmith-stretch.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace hvda;

namespace
{
double median(std::vector<double> v)
{
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return !std::isfinite(x); }), v.end());
    if (v.empty()) return NAN;
    std::sort(v.begin(), v.end());
    const size_t m = v.size() / 2;
    return v.size() % 2 ? v[m] : 0.5 * (v[m - 1] + v[m]);
}
double mean(const std::vector<double>& v)
{
    double s = 0;
    size_t c = 0;
    for (double x : v) if (std::isfinite(x)) { s += x; ++c; }
    return c ? s / double(c) : NAN;
}
double rms(const std::vector<double>& v)
{
    double s = 0;
    size_t c = 0;
    for (double x : v) if (std::isfinite(x)) { s += x * x; ++c; }
    return c ? std::sqrt(s / double(c)) : NAN;
}
double pct(std::vector<double> v, double p)
{
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return !std::isfinite(x); }), v.end());
    if (v.empty()) return NAN;
    std::sort(v.begin(), v.end());
    const double idx = p / 100.0 * double(v.size() - 1);
    const size_t i = size_t(std::floor(idx));
    const double f = idx - double(i);
    return i + 1 < v.size() ? v[i] * (1 - f) + v[i + 1] * f : v[i];
}

AudioBuffer loadExcerpt(const std::string& path, double seconds)
{
    AudioBuffer full = readWav(path);
    size_t first = 0;
    for (; first < full.frames(); ++first)
    {
        bool nz = false;
        for (const auto& ch : full.data) if (ch[first] != 0.f) { nz = true; break; }
        if (nz) break;
    }
    size_t len = full.frames() - first;
    if (seconds > 0) len = std::min(len, size_t(seconds * full.sampleRate));
    AudioBuffer o;
    o.sampleRate = full.sampleRate;
    o.channels = full.channels;
    o.data.resize(full.data.size());
    for (size_t c = 0; c < full.data.size(); ++c)
        o.data[c].assign(full.data[c].begin() + long(first), full.data[c].begin() + long(first + len));
    return o;
}
std::vector<float> monoMix(const AudioBuffer& b)
{
    std::vector<float> m(b.frames(), 0.f);
    for (size_t i = 0; i < m.size(); ++i)
    {
        double s = 0;
        for (const auto& ch : b.data) s += ch[i];
        m[i] = float(s / double(b.channels));
    }
    return m;
}

struct Analysis
{
    std::vector<float> mono;
    PitchTrack track;
    std::vector<Segment> segs;
    PitchMarks marks;
};
Analysis analyse(const std::vector<float>& mono, double sr, const std::vector<Segment>* segsGiven = nullptr)
{
    Analysis a;
    a.mono = mono;
    a.track = trackPitch(mono.data(), mono.size(), sr);
    a.segs = segsGiven ? *segsGiven : classifySegments(mono.data(), mono.size(), sr, a.track);
    a.marks = findPitchMarks(mono.data(), mono.size(), sr, a.track, a.segs);
    return a;
}

SegmentClass classAt(const std::vector<Segment>& segs, int64_t p)
{
    auto it = std::upper_bound(segs.begin(), segs.end(), p, [](int64_t v, const Segment& s) { return v < s.end; });
    return it == segs.end() || p < it->start ? SegmentClass::Silence : it->cls;
}
int64_t edgeDist(const std::vector<Segment>& segs, int64_t p)
{
    auto it = std::upper_bound(segs.begin(), segs.end(), p, [](int64_t v, const Segment& s) { return v < s.end; });
    if (it == segs.end() || p < it->start) return 0;
    return std::min(p - it->start, it->end - p);
}
bool voicedCore(const std::vector<Segment>& segs, int64_t p, int64_t guard)
{
    return classAt(segs, p) == SegmentClass::Voiced && edgeDist(segs, p) >= guard;
}

/// Two cascaded RBJ band-passes, zero-phase (forward-backward).
std::vector<float> bandpass(const std::vector<float>& x, double sr, double lo, double hi)
{
    std::vector<float> y = x;
    const double f0 = std::sqrt(lo * hi), bw = std::log2(hi / lo);
    const double w0 = 2 * M_PI * f0 / sr, al = std::sin(w0) * std::sinh(std::log(2.0) / 2 * bw * w0 / std::sin(w0));
    const double a0 = 1 + al, b0 = al / a0, b2 = -al / a0, a1 = -2 * std::cos(w0) / a0, a2 = (1 - al) / a0;
    for (int pass = 0; pass < 2; ++pass)
    {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& v : y)
        {
            const double in = v, o = b0 * in + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = in; y2 = y1; y1 = o;
            v = float(o);
        }
        std::reverse(y.begin(), y.end());
    }
    return y;
}
[[maybe_unused]] std::vector<float> lowpass(const std::vector<float>& x, double sr, double fc)
{
    std::vector<float> y = x;
    const double w0 = 2 * M_PI * fc / sr, al = std::sin(w0) / (2 * 0.7071);
    const double a0 = 1 + al, b0 = (1 - std::cos(w0)) / 2 / a0, b1 = (1 - std::cos(w0)) / a0, b2 = b0, a1 = -2 * std::cos(w0) / a0,
                 a2 = (1 - al) / a0;
    for (int pass = 0; pass < 2; ++pass)
    {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& v : y)
        {
            const double in = v, o = b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = in; y2 = y1; y1 = o;
            v = float(o);
        }
        std::reverse(y.begin(), y.end());
    }
    return y;
}

// ---- FFT (radix 2) ----
void fft(std::vector<std::complex<double>>& a)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1)
    {
        const double ang = -2 * M_PI / double(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len)
        {
            std::complex<double> w(1);
            for (size_t j = 0; j < len / 2; ++j)
            {
                const auto u = a[i + j], v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// ---- metrics ----
struct Metrics
{
    // micro-pitch
    double centsRms = NAN;    ///< RMS of (out cents - in cents - intended shift), frames voiced in both
    double centsMed = NAN;    ///< median absolute of the same
    double jitIn = NAN, jitOut = NAN;
    double xjIn = NAN, xjOut = NAN;     ///< picker-independent (waveform-matching) jitter   ///< mean local period jitter (marks re-analysed with the same picker)
    double vibIn = NAN, vibOut = NAN;   ///< RMS of the 3-9 Hz cents band
    double vibRateIn = NAN, vibRateOut = NAN; ///< zero-crossing rate of that band / 2 (Hz)
    double microIn = NAN, microOut = NAN;     ///< RMS of cents minus its 40 ms moving mean (fast f0 wobble)
    double driftErr = NAN;   ///< RMS of the slow (300 ms) cents error after the intended shift, mean per run removed
    // amplitude
    double shimIn = NAN, shimOut = NAN; ///< mean local per-period RMS shimmer
    double envCorr = NAN;               ///< correlation of the 2-20 ms log-envelope band, out vs in
    double levelDb = NAN;               ///< voiced RMS out re in
    // aperiodicity (median 1 - NACF at the expected period) per band
    double ap[3][2] = {{NAN, NAN}, {NAN, NAN}, {NAN, NAN}}; ///< [band][in, out]
    double crestIn = NAN, crestOut = NAN; ///< median HF (1-5 kHz) crest per voiced 20 ms frame
    double fluxSpikeOut = NAN; ///< fraction of voiced frames with flux above the input's 99th percentile
    double fluxMedRatio = NAN;
    double repIn = NAN, repOut = NAN; ///< fraction of consecutive tracker-grid periods with NCC > 0.99 (5-10 kHz band)
};

/// Period-level jitter and shimmer from marks, Voiced cores only.
void jitShim(const std::vector<float>& x, const std::vector<int64_t>& m, const std::vector<Segment>& segs, double sr,
             double& jit, double& shim)
{
    std::vector<double> J, S;
    const int64_t guard = int64_t(0.015 * sr);
    for (size_t i = 0; i + 2 < m.size(); ++i)
    {
        if (!voicedCore(segs, m[i], guard) || !voicedCore(segs, m[i + 2], guard)) continue;
        const double p1 = double(m[i + 1] - m[i]), p2 = double(m[i + 2] - m[i + 1]);
        if (p2 / p1 > 1.4 || p2 / p1 < 0.7 || p1 > 0.025 * sr) continue;
        J.push_back(std::fabs(p2 - p1) / (0.5 * (p1 + p2)));
        auto pr = [&](int64_t a, int64_t b) {
            double s = 0;
            for (int64_t t = a; t < b; ++t) s += double(x[size_t(t)]) * x[size_t(t)];
            return std::sqrt(s / double(std::max<int64_t>(1, b - a)));
        };
        const double a1 = pr(m[i], m[i + 1]), a2 = pr(m[i + 1], m[i + 2]);
        if (a1 + a2 > 0) S.push_back(std::fabs(a2 - a1) / (0.5 * (a1 + a2)));
    }
    jit = mean(J);
    shim = mean(S);
}

std::vector<double> movingMean(const std::vector<double>& v, int half)
{
    std::vector<double> o(v.size(), NAN);
    for (size_t i = 0; i < v.size(); ++i)
    {
        double s = 0;
        int c = 0;
        for (long k = long(i) - half; k <= long(i) + half; ++k)
            if (k >= 0 && k < long(v.size()) && std::isfinite(v[size_t(k)])) { s += v[size_t(k)]; ++c; }
        if (c) o[i] = s / c;
    }
    return o;
}

/// Contiguous stretches of frames (index ranges) where pred holds.
std::vector<std::pair<size_t, size_t>> stretches(size_t n, const std::function<bool(size_t)>& pred, size_t minLen)
{
    std::vector<std::pair<size_t, size_t>> r;
    size_t i = 0;
    while (i < n)
    {
        if (!pred(i)) { ++i; continue; }
        size_t j = i;
        while (j < n && pred(j)) ++j;
        if (j - i >= minLen) r.emplace_back(i, j);
        i = j;
    }
    return r;
}

/// NACF of a band signal at the best lag within +/-3 % of P around c (30 ms window).
double nacfAt(const std::vector<float>& y, int64_t c, double P, int64_t win)
{
    const int64_t lo = int64_t(std::floor(0.97 * P)), hi = int64_t(std::ceil(1.03 * P));
    double best = -1;
    for (int64_t L = lo; L <= hi; ++L)
    {
        double xy = 0, xx = 0, yy = 0;
        for (int64_t t = c - win / 2; t < c + win / 2; ++t)
        {
            if (t < 0 || t + L >= int64_t(y.size())) continue;
            xy += double(y[size_t(t)]) * y[size_t(t + L)];
            xx += double(y[size_t(t)]) * y[size_t(t)];
            yy += double(y[size_t(t + L)]) * y[size_t(t + L)];
        }
        if (xx > 0 && yy > 0) best = std::max(best, xy / std::sqrt(xx * yy));
    }
    return best;
}

std::vector<double> fluxFrames(const std::vector<float>& x, double sr, const std::vector<Segment>& segs, int64_t& hopOut,
                               std::vector<int64_t>& centres)
{
    const size_t N = 1024;
    const int64_t hop = 256;
    hopOut = hop;
    std::vector<double> win(N);
    for (size_t i = 0; i < N; ++i) win[i] = 0.5 - 0.5 * std::cos(2 * M_PI * double(i) / double(N));
    const size_t k0 = size_t(200.0 * N / sr), k1 = std::min(N / 2, size_t(10000.0 * N / sr));
    std::vector<double> prev, flux;
    for (int64_t s = 0; s + int64_t(N) < int64_t(x.size()); s += hop)
    {
        std::vector<std::complex<double>> a(N);
        for (size_t i = 0; i < N; ++i) a[i] = win[i] * x[size_t(s) + i];
        fft(a);
        std::vector<double> mag(k1 - k0);
        for (size_t k = k0; k < k1; ++k) mag[k - k0] = 10 * std::log10(std::norm(a[k]) + 1e-10);
        const int64_t c = s + int64_t(N / 2);
        if (!prev.empty())
        {
            double f = 0;
            for (size_t k = 0; k < mag.size(); ++k) f += std::max(0.0, mag[k] - prev[k]);
            f /= double(mag.size());
            if (voicedCore(segs, c, int64_t(0.025 * sr)))
            {
                flux.push_back(f);
                centres.push_back(c);
            }
        }
        prev = mag;
    }
    return flux;
}


/// Consecutive-period distance d_k = 1 - NCC(period k, period k+1) along the marks (Voiced cores),
/// and its normalised autocorrelation at lags 1..maxLag pooled over stretches of >= 40 periods.
std::vector<double> periodDistanceAcf(const std::vector<float>& x, const std::vector<int64_t>& m, const std::vector<Segment>& segs,
                                      double sr, int maxLag)
{
    std::vector<double> acc(size_t(maxLag + 1), 0.0), cnt(size_t(maxLag + 1), 0.0);
    std::vector<double> d;
    auto flush = [&]() {
        if (d.size() >= 40)
        {
            const double mu = mean(d);
            double v = 0;
            for (double z : d) v += (z - mu) * (z - mu);
            v /= double(d.size());
            if (v > 0)
                for (int L = 1; L <= maxLag; ++L)
                {
                    double s = 0;
                    for (size_t k = 0; k + size_t(L) < d.size(); ++k) s += (d[k] - mu) * (d[k + size_t(L)] - mu);
                    acc[size_t(L)] += s / double(d.size() - size_t(L)) / v * double(d.size());
                    cnt[size_t(L)] += double(d.size());
                }
        }
        d.clear();
    };
    const int64_t guard = int64_t(0.015 * sr);
    for (size_t i = 0; i + 2 < m.size(); ++i)
    {
        const int64_t p1 = m[i + 1] - m[i], p2 = m[i + 2] - m[i + 1];
        if (!voicedCore(segs, m[i], guard) || !voicedCore(segs, m[i + 2], guard) || double(p2) / double(p1) > 1.4 ||
            double(p2) / double(p1) < 0.7) { flush(); continue; }
        const int64_t L = std::min(p1, p2);
        double xy = 0, xx = 0, yy = 0;
        for (int64_t t = 0; t < L; ++t)
        {
            const double a = x[size_t(m[i] + t)], b = x[size_t(m[i + 1] + t)];
            xy += a * b; xx += a * a; yy += b * b;
        }
        d.push_back(xx > 0 && yy > 0 ? 1 - xy / std::sqrt(xx * yy) : 0);
    }
    flush();
    for (int L = 1; L <= maxLag; ++L) acc[size_t(L)] = cnt[size_t(L)] > 0 ? acc[size_t(L)] / cnt[size_t(L)] : NAN;
    return acc;
}


/// Picker-independent jitter: walk Voiced cores one expected period at a time; at each step the local
/// period is the best-NCC lag (0.8-1.25 P, parabolic refinement) between one period and the next.
/// Returns mean |T_i+1 - T_i| / mean T over consecutive steps.
double xcorrJitter(const std::vector<float>& x, const Analysis& A, double sr, const PitchMap& shift)
{
    std::vector<double> J;
    const int64_t guard = int64_t(0.020 * sr);
    double prevT = NAN;
    int64_t c = 0;
    const int64_t n = int64_t(x.size());
    while (c < n)
    {
        const double hz = A.track.hzAt(c);
        if (hz <= 0 || !voicedCore(A.segs, c, guard)) { prevT = NAN; c += int64_t(0.005 * sr); continue; }
        const double P = sr / hz / std::exp2(shift.centsAtExact(double(c)) / 1200.0);
        const int64_t W = int64_t(std::lround(P));
        const int64_t lo = int64_t(std::floor(0.8 * P)), hi = int64_t(std::ceil(1.25 * P));
        if (c + hi + W + 1 >= n) break;
        std::vector<double> r(size_t(hi - lo + 1));
        for (int64_t L = lo; L <= hi; ++L)
        {
            double xy = 0, xx = 0, yy = 0;
            for (int64_t t = c; t < c + W; ++t)
            {
                const double a = x[size_t(t)], b = x[size_t(t + L)];
                xy += a * b; xx += a * a; yy += b * b;
            }
            r[size_t(L - lo)] = xx > 0 && yy > 0 ? xy / std::sqrt(xx * yy) : -1;
        }
        size_t k = size_t(std::max_element(r.begin(), r.end()) - r.begin());
        double T = double(lo + int64_t(k));
        if (k > 0 && k + 1 < r.size())
        {
            const double d = r[k - 1] - 2 * r[k] + r[k + 1];
            if (d < 0) T += 0.5 * (r[k - 1] - r[k + 1]) / d;
        }
        if (r[k] < 0.5) { prevT = NAN; c += W; continue; }
        if (std::isfinite(prevT) && T / prevT < 1.3 && T / prevT > 0.77) J.push_back(std::fabs(T - prevT) / (0.5 * (T + prevT)));
        prevT = T;
        c += int64_t(std::lround(T));
    }
    return mean(J);
}

Metrics measure(const Analysis& in, const std::vector<float>& outMono, double sr, const PitchMap& shift, Analysis* outA = nullptr)
{
    Metrics m;
    Analysis o = analyse(outMono, sr, &in.segs);
    const int64_t guard = int64_t(0.020 * sr);
    // ---- micro-pitch ----
    const auto& fi = in.track.frames;
    const auto& fo = o.track.frames;
    const size_t nf = std::min(fi.size(), fo.size());
    std::vector<double> ci(nf, NAN), co(nf, NAN), err(nf, NAN);
    for (size_t k = 0; k < nf; ++k)
    {
        const int64_t p = fi[k].samplePos;
        if (!fi[k].voiced || !fo[k].voiced || !voicedCore(in.segs, p, guard)) continue;
        ci[k] = 1200 * std::log2(fi[k].hz / 440.0);
        co[k] = 1200 * std::log2(fo[k].hz / 440.0) - shift.centsAtExact(double(p));
        err[k] = co[k] - ci[k];
        if (std::fabs(err[k]) > 600) { err[k] = ci[k] = co[k] = NAN; } // octave error: not micro-pitch
    }
    m.centsRms = rms(err);
    {
        std::vector<double> a;
        for (double e : err) if (std::isfinite(e)) a.push_back(std::fabs(e));
        m.centsMed = median(a);
    }
    const double hopSec = double(in.track.hop) / sr;
    const int half300 = int(std::lround(0.150 / hopSec)), half40 = int(std::lround(0.020 / hopSec)), half60 = int(std::lround(0.030 / hopSec));
    std::vector<double> vibI, vibO, micI, micO, drift;
    double zcI = 0, zcO = 0, durV = 0;
    for (auto [a, b] : stretches(nf, [&](size_t k) { return std::isfinite(err[k]); }, size_t(0.3 / hopSec)))
    {
        std::vector<double> si(ci.begin() + long(a), ci.begin() + long(b)), so(co.begin() + long(a), co.begin() + long(b));
        const auto slowI = movingMean(si, half300), slowO = movingMean(so, half300);
        const auto midI = movingMean(si, half60), midO = movingMean(so, half60);
        const auto fastI = movingMean(si, half40), fastO = movingMean(so, half40);
        std::vector<double> bi, bo, de;
        for (size_t k = 0; k < si.size(); ++k)
        {
            bi.push_back(midI[k] - slowI[k]);
            bo.push_back(midO[k] - slowO[k]);
            micI.push_back(si[k] - fastI[k]);
            micO.push_back(so[k] - fastO[k]);
            de.push_back(slowO[k] - slowI[k]);
        }
        const double dm = mean(de);
        for (double d : de) drift.push_back(d - dm);
        for (size_t k = 1; k < bi.size(); ++k)
        {
            zcI += (bi[k - 1] < 0) != (bi[k] < 0);
            zcO += (bo[k - 1] < 0) != (bo[k] < 0);
        }
        durV += double(si.size()) * hopSec;
        vibI.insert(vibI.end(), bi.begin(), bi.end());
        vibO.insert(vibO.end(), bo.begin(), bo.end());
    }
    m.vibIn = rms(vibI);
    m.vibOut = rms(vibO);
    m.vibRateIn = durV > 0 ? zcI / 2 / durV : NAN;
    m.vibRateOut = durV > 0 ? zcO / 2 / durV : NAN;
    m.microIn = rms(micI);
    m.microOut = rms(micO);
    m.driftErr = rms(drift);
    jitShim(in.mono, in.marks.marks, in.segs, sr, m.jitIn, m.shimIn);
    m.xjIn = xcorrJitter(in.mono, in, sr, PitchMap{});
    m.xjOut = xcorrJitter(outMono, in, sr, shift);
    jitShim(outMono, o.marks.marks, in.segs, sr, m.jitOut, m.shimOut);

    // ---- level and envelope band ----
    {
        double ei = 0, eo = 0;
        for (size_t t = 0; t < outMono.size(); ++t)
            if (voicedCore(in.segs, int64_t(t), guard)) { ei += double(in.mono[t]) * in.mono[t]; eo += double(outMono[t]) * outMono[t]; }
        m.levelDb = 10 * std::log10((eo + 1e-20) / (ei + 1e-20));
        const int64_t hop = int64_t(0.001 * sr), w = int64_t(0.002 * sr);
        std::vector<double> li, lo;
        std::vector<char> ok;
        for (int64_t c = w; c + w < int64_t(outMono.size()); c += hop)
        {
            double a = 0, b = 0;
            for (int64_t t = c - w / 2; t < c + w / 2; ++t) { a += double(in.mono[size_t(t)]) * in.mono[size_t(t)]; b += double(outMono[size_t(t)]) * outMono[size_t(t)]; }
            li.push_back(10 * std::log10(a / double(w) + 1e-12));
            lo.push_back(10 * std::log10(b / double(w) + 1e-12));
            ok.push_back(voicedCore(in.segs, c, guard));
        }
        const auto si = movingMean(li, 10), so = movingMean(lo, 10);
        double sxy = 0, sxx = 0, syy = 0;
        std::vector<double> bi, bo;
        for (size_t k = 0; k < li.size(); ++k)
            if (ok[k]) { bi.push_back(li[k] - si[k]); bo.push_back(lo[k] - so[k]); }
        const double mi = mean(bi), mo = mean(bo);
        for (size_t k = 0; k < bi.size(); ++k) { sxy += (bi[k] - mi) * (bo[k] - mo); sxx += (bi[k] - mi) * (bi[k] - mi); syy += (bo[k] - mo) * (bo[k] - mo); }
        m.envCorr = sxx > 0 && syy > 0 ? sxy / std::sqrt(sxx * syy) : NAN;
    }

    // ---- aperiodicity per band, at the expected period (input track, shifted for the output) ----
    {
        const double bands[3][2] = {{70, 2000}, {2000, 5000}, {5000, 10000}};
        const int64_t hop = int64_t(0.010 * sr), win = int64_t(0.030 * sr);
        for (int b = 0; b < 3; ++b)
        {
            if (bands[b][1] > 0.45 * sr) continue;
            const auto yi = bandpass(in.mono, sr, bands[b][0], bands[b][1]);
            const auto yo = bandpass(outMono, sr, bands[b][0], bands[b][1]);
            std::vector<double> ai, ao;
            for (int64_t c = win; c + 2 * win < int64_t(yi.size()); c += hop)
            {
                if (!voicedCore(in.segs, c, guard)) continue;
                const double hz = in.track.hzAt(c);
                if (hz <= 0) continue;
                const double P = sr / hz;
                const double Po = P / std::exp2(shift.centsAtExact(double(c)) / 1200.0);
                ai.push_back(1 - std::clamp(nacfAt(yi, c, P, win), 0.0, 1.0));
                ao.push_back(1 - std::clamp(nacfAt(yo, c, Po, win), 0.0, 1.0));
            }
            m.ap[b][0] = median(ai);
            m.ap[b][1] = median(ao);
        }
        // Period repetition in the 5-10 kHz band (noise copied period to period: PSOLA repeats).
        if (0.45 * sr > 10000)
        {
            const auto yi = bandpass(in.mono, sr, 2000, 8000), yo = bandpass(outMono, sr, 2000, 8000);
            int ri = 0, ro = 0, cnt = 0;
            for (int64_t c = win; c + 2 * win < int64_t(yi.size()); c += hop / 2)
            {
                if (!voicedCore(in.segs, c, guard)) continue;
                const double hz = in.track.hzAt(c);
                if (hz <= 0) continue;
                const double P = sr / hz, Po = P / std::exp2(shift.centsAtExact(double(c)) / 1200.0);
                ri += nacfAt(yi, c, P, int64_t(P)) > 0.9;
                ro += nacfAt(yo, c, Po, int64_t(Po)) > 0.9;
                ++cnt;
            }
            m.repIn = cnt ? double(ri) / cnt : NAN;
            m.repOut = cnt ? double(ro) / cnt : NAN;
        }
    }
    // ---- HF crest (pulse sharpness / phase coherence proxy) ----
    {
        const auto yi = bandpass(in.mono, sr, 1000, 5000), yo = bandpass(outMono, sr, 1000, 5000);
        const int64_t w = int64_t(0.020 * sr);
        std::vector<double> a, b;
        for (int64_t s = 0; s + w < int64_t(yi.size()); s += w)
        {
            if (!voicedCore(in.segs, s + w / 2, guard)) continue;
            auto crest = [&](const std::vector<float>& y) {
                double pk = 0, e = 0;
                for (int64_t t = s; t < s + w; ++t) { pk = std::max(pk, double(std::fabs(y[size_t(t)]))); e += double(y[size_t(t)]) * y[size_t(t)]; }
                return e > 0 ? pk / std::sqrt(e / double(w)) : NAN;
            };
            a.push_back(crest(yi));
            b.push_back(crest(yo));
        }
        m.crestIn = median(a);
        m.crestOut = median(b);
    }
    // ---- spectral flux spikes ----
    {
        int64_t hop;
        std::vector<int64_t> ci2, co2;
        const auto fi2 = fluxFrames(in.mono, sr, in.segs, hop, ci2), fo2 = fluxFrames(outMono, sr, in.segs, hop, co2);
        const double thr = pct(fi2, 99);
        size_t c = 0;
        for (double f : fo2) c += f > thr;
        if (const char* pr = std::getenv("HVDA_PROBE"))
        {
            double t0 = 0, t1 = 0;
            std::sscanf(pr, "%lf,%lf", &t0, &t1);
            for (size_t k = 0; k < fo2.size(); ++k)
            {
                const double t = double(co2[k]) / sr;
                if (t < t0 || t > t1) continue;
                const auto it = std::lower_bound(ci2.begin(), ci2.end(), co2[k]);
                const double fin = it != ci2.end() && *it == co2[k] ? fi2[size_t(it - ci2.begin())] : NAN;
                std::fprintf(stderr, "probe t=%.4f out=%.2f in=%.2f f0=%.1f\n", t, fo2[k], fin, double(in.track.hzAt(co2[k])));
            }
        }
        if (std::getenv("HVDA_SPIKES"))
            for (size_t k = 0; k < fo2.size(); ++k)
                if (fo2[k] > thr)
                {
                    // input flux at the same frame (centres coincide: same grid and segments)
                    const auto it = std::lower_bound(ci2.begin(), ci2.end(), co2[k]);
                    const double fin = it != ci2.end() && *it == co2[k] ? fi2[size_t(it - ci2.begin())] : NAN;
                    std::fprintf(stderr, "spike t=%.4f flux=%.2f in=%.2f thr=%.2f\n", double(co2[k]) / sr, fo2[k], fin, thr);
                }
        m.fluxSpikeOut = fo2.empty() ? NAN : double(c) / double(fo2.size());
        m.fluxMedRatio = median(fo2) / median(fi2);
    }
    if (std::getenv("HVDA_ACF"))
    {
        const auto ai = periodDistanceAcf(in.mono, in.marks.marks, in.segs, sr, 20);
        const auto ao = periodDistanceAcf(outMono, o.marks.marks, in.segs, sr, 20);
        std::fprintf(stderr, "acf in :");
        for (int L = 1; L <= 20; ++L) std::fprintf(stderr, " %5.2f", ai[size_t(L)]);
        std::fprintf(stderr, "\nacf out:");
        for (int L = 1; L <= 20; ++L) std::fprintf(stderr, " %5.2f", ao[size_t(L)]);
        std::fprintf(stderr, "\n");
    }
    if (outA) *outA = std::move(o);
    return m;
}

// ---- renders ----
struct Variant
{
    std::string name, what;
    GrainEngineDebugOptions dbg{};
    bool formant = true;
};

AudioBuffer renderHvda(const AudioBuffer& in, const Analysis& A, const PitchMap& pm, const Variant& v)
{
    GrainEngine eng(in.sampleRate);
    eng.setDebugOptions(v.dbg);
    TimeMap id;
    AudioBuffer out;
    eng.process(in, A.marks, A.segs, pm, id, out, 0, eng.outputLength(in, A.segs, pm, id));
    if (v.formant) FormantCorrector(in.sampleRate).apply(in, out, A.track, pm, A.segs, PitchMap{});
    return out;
}

AudioBuffer renderSignalsmith(const AudioBuffer& in, const PitchMap& pm)
{
    signalsmith::stretch::SignalsmithStretch<float> st(12345);
    st.presetDefault(in.channels, float(in.sampleRate));
    st.setFormantFactor(1.0f, true);
    const int n = int(in.frames());
    const int lat = st.inputLatency() + st.outputLatency();
    const size_t total = size_t(n + lat), C = size_t(in.channels);
    std::vector<std::vector<float>> ib(C, std::vector<float>(total, 0.f)), ob(C, std::vector<float>(total, 0.f));
    for (size_t c = 0; c < C; ++c) std::copy(in.data[c].begin(), in.data[c].end(), ib[c].begin());
    constexpr size_t chunk = 256;
    std::vector<float*> ip(C), op(C);
    for (size_t p = 0; p < total; p += chunk)
    {
        const size_t mm = std::min(chunk, total - p);
        const double src = std::max(0.0, double(p) - lat + double(mm) / 2.0);
        st.setTransposeSemitones(float(pm.centsAtExact(src) / 100.0));
        for (size_t c = 0; c < C; ++c) { ip[c] = ib[c].data() + p; op[c] = ob[c].data() + p; }
        st.process(ip.data(), int(mm), op.data(), int(mm));
    }
    AudioBuffer out;
    out.sampleRate = in.sampleRate;
    out.channels = in.channels;
    out.data.resize(C);
    for (size_t c = 0; c < C; ++c) out.data[c].assign(ob[c].begin() + lat, ob[c].begin() + lat + n);
    return out;
}

/// The pre-6.9 correct-mode map (tools/spike/SpikeCli.cpp correctionMap): one value per note, ~10 ms ramps.
PitchMap legacyCorrection(const std::vector<CrudeNote>& notes, double sr, double strength)
{
    PitchMap pm;
    const int64_t halfRamp = int64_t(std::lround(0.005 * sr));
    auto push = [&](int64_t pos, float c) {
        if (!pm.cents.empty() && pos <= pm.cents.back().first) pos = pm.cents.back().first + 1;
        pm.cents.emplace_back(pos, c);
    };
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const auto& n = notes[i];
        const double c = n.centreCents;
        const float s = float(strength * (std::round(c / 100.0) * 100.0 - c));
        const bool adjPrev = i > 0 && notes[i - 1].range.end >= n.range.start;
        const bool adjNext = i + 1 < notes.size() && notes[i + 1].range.start <= n.range.end;
        const int64_t mid = (n.range.start + n.range.end) / 2;
        push(std::min(n.range.start + (adjPrev ? halfRamp : 0), mid), s);
        push(std::max(n.range.end - (adjNext ? halfRamp : 0), mid), s);
    }
    return pm;
}

/// Correct-mode transition / short-note report for one map.
std::string correctReport(const Analysis& A, const std::vector<CrudeNote>& notes, const PitchMap& pm, const Analysis* outA, double sr)
{
    char b[512];
    std::string s;
    int nShort = 0, adj = 0;
    double shortShift = 0, longShift = 0;
    int nLong = 0;
    std::vector<double> jumps, mapSlope, mapCurvs, inSlope, outSlope;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const double dur = double(notes[i].range.end - notes[i].range.start) / sr;
        const double c = notes[i].centreCents, full = std::round(c / 100.0) * 100.0 - c;
        // Achieved shift: median of the map over the note's voiced frames.
        std::vector<double> sh;
        for (int64_t p = notes[i].range.start; p < notes[i].range.end; p += int64_t(0.005 * sr)) sh.push_back(pm.centsAtExact(double(p)));
        const double got = median(sh);
        const double frac = std::fabs(full) > 5 ? got / full : NAN;
        if (dur < 0.150) { ++nShort; shortShift += std::isfinite(frac) ? frac : 0; }
        else { ++nLong; longShift += std::isfinite(frac) ? frac : 0; }
        if (i + 1 < notes.size() && notes[i + 1].range.start <= notes[i].range.end)
        {
            ++adj;
            const int64_t j = notes[i].range.end;
            const int64_t w = int64_t(0.040 * sr);
            double maxMap = 0, mapCurv = 0;
            const int64_t h5 = int64_t(0.005 * sr);
            for (int64_t p = j - w; p < j + w; p += int64_t(0.001 * sr))
            {
                maxMap = std::max(maxMap, std::fabs(pm.centsAtExact(double(p + int64_t(0.001 * sr))) - pm.centsAtExact(double(p))));
                mapCurv = std::max(mapCurv, std::fabs(pm.centsAtExact(double(p + h5)) - 2 * pm.centsAtExact(double(p)) + pm.centsAtExact(double(p - h5))));
            }
            // Max |second difference| (cents per 5 ms frame^2) of a track's contour near the join.
            auto curv = [&](const PitchTrack& t) {
                double mx = 0;
                for (size_t k = 1; k + 1 < t.frames.size(); ++k)
                {
                    const auto& a = t.frames[k - 1];
                    const auto& c0 = t.frames[k];
                    const auto& d = t.frames[k + 1];
                    if (c0.samplePos < j - w || c0.samplePos > j + w || !a.voiced || !c0.voiced || !d.voiced) continue;
                    const double v = 1200 * std::log2(d.hz / c0.hz) - 1200 * std::log2(c0.hz / a.hz);
                    if (std::fabs(v) < 300) mx = std::max(mx, std::fabs(v));
                }
                return mx;
            };
            jumps.push_back(std::fabs(pm.centsAtExact(double(notes[i + 1].range.start + int64_t(0.03 * sr))) - pm.centsAtExact(double(j - int64_t(0.03 * sr)))));
            mapSlope.push_back(maxMap); // cents per ms
            mapCurvs.push_back(mapCurv);
            inSlope.push_back(curv(A.track));
            if (outA) outSlope.push_back(curv(outA->track));
        }
    }
    std::snprintf(b, sizeof b,
                  "notes %zu, < 150 ms: %d (mean achieved/full shift %.2f), >= 150 ms mean achieved/full %.2f; adjacent joins %d: "
                  "median shift jump %.1f c, map max slope median %.2f c/ms (p90 %.2f), map max curvature median %.1f c/frame^2 (p90 %.1f), "
                  "contour max curvature near joins median in %.1f -> out %.1f (p90 in %.1f -> out %.1f)\n",
                  notes.size(), nShort, nShort ? shortShift / nShort : NAN, nLong ? longShift / nLong : NAN, adj, median(jumps),
                  median(mapSlope), pct(mapSlope, 90), median(mapCurvs), pct(mapCurvs, 90), median(inSlope), median(outSlope), pct(inSlope, 90), pct(outSlope, 90));
    s += b;
    return s;
}

void writeWavFile(const fs::path& p, const AudioBuffer& b) { writeWav(p.string(), b, 24); }

std::string fmt(double v, const char* f = "%.3f")
{
    char b[32];
    if (!std::isfinite(v)) return "n/a";
    std::snprintf(b, sizeof b, f, v);
    return b;
}
} // namespace

int main(int argc, char** argv)
{
    std::string list = "tools/spike/preview_inputs.local.txt", outName = "diag_v6", only, varSel;
    double seconds = 30.0;
    bool renderAll = true;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a.rfind("--list=", 0) == 0) list = a.substr(7);
        else if (a.rfind("--out=", 0) == 0) outName = a.substr(6);
        else if (a.rfind("--seconds=", 0) == 0) seconds = std::stod(a.substr(10));
        else if (a.rfind("--ids=", 0) == 0) only = a.substr(6);
        else if (a.rfind("--variants=", 0) == 0) varSel = a.substr(11);
        else if (a == "--no-wav") renderAll = false;
        else { std::fprintf(stderr, "usage: hvda_humanize [--list=f] [--out=diag_v6] [--seconds=30] [--ids=p01,p02] [--variants=a,b] [--no-wav]\n"); return 2; }
    }
    if (outName.empty() || outName.find('/') != std::string::npos || outName.find("..") != std::string::npos)
    {
        std::fprintf(stderr, "--out takes a plain folder name under tools/spike/out/\n");
        return 2;
    }
    const fs::path outDir = fs::path("tools/spike/out") / outName;
    fs::create_directories(outDir);
    std::vector<std::string> paths;
    {
        std::ifstream f(list);
        std::string line;
        while (std::getline(f, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            paths.push_back(line);
        }
    }

    std::vector<Variant> variants;
    {
        Variant base{"base", "production engine + formant"};
        variants.push_back(base);
        Variant v2{"grain2", "two-period grains (windowScale 1.0)"};
        v2.dbg.windowScale = 1.0;
        variants.push_back(v2);
        Variant v2b{"grain3", "three-period grains (windowScale 1.5)"};
        v2b.dbg.windowScale = 1.5;
        variants.push_back(v2b);
        Variant v3{"nolevel", "level-match gain off"};
        v3.dbg.disableLevelMatch = true;
        variants.push_back(v3);
        Variant v4{"noformant", "FormantCorrector skipped"};
        v4.formant = false;
        variants.push_back(v4);
        // Grain-selection dither and grain-content interpolation were measured with engine debug
        // options kept out of the tree (task 6.9 report; patch in tools/spike/out/diag_v6/engine_isolation.patch).
    }
    auto wanted = [&](const std::string& n) { return varSel.empty() || ("," + varSel + ",").find("," + n + ",") != std::string::npos; };

    for (size_t pi = 0; pi < paths.size(); ++pi)
    {
        char idb[8];
        std::snprintf(idb, sizeof idb, "p%02zu", pi + 1);
        const std::string id = idb;
        if (!only.empty() && ("," + only + ",").find("," + id + ",") == std::string::npos) continue;
        if (!fs::exists(paths[pi])) { std::printf("%s: missing\n", id.c_str()); continue; }
        std::FILE* md = std::fopen((outDir / ("humanize_" + id + ".md")).string().c_str(), "w");
        const AudioBuffer in = loadExcerpt(paths[pi], seconds);
        const double sr = in.sampleRate;
        const Analysis A = analyse(monoMix(in), sr);
        const auto notes = crudeNotes(A.track, A.segs);
        std::fprintf(md, "\n## %s (%.1f s, %.0f Hz)\n\n", id.c_str(), double(in.frames()) / sr, sr);
        std::printf("%s analysed\n", id.c_str());
        if (renderAll) writeWavFile(outDir / (id + "__orig.wav"), in);

        struct Job { std::string tag; PitchMap pm; };
        std::vector<Job> jobs;
        jobs.push_back({"+200c", PitchMap{{{0, 200.f}}}});
        jobs.push_back({"-200c", PitchMap{{{0, -200.f}}}});
        jobs.push_back({"correct_legacy", legacyCorrection(notes, sr, 1.0)});
        {
            HumanizeParams shortOnly;
            shortOnly.minGlideCents = 1e9;
            shortOnly.fallbackHalfSec = 0.005; // legacy 10 ms ramps
            HumanizeParams glideOnly;
            glideOnly.fullCorrectionSec = glideOnly.noCorrectionSec = 0.0;
            jobs.push_back({"correct_shortscale", humanizedCorrection(notes, A.track, sr, shortOnly)});
            jobs.push_back({"correct_glide", humanizedCorrection(notes, A.track, sr, glideOnly)});
            jobs.push_back({"correct_human", humanizedCorrection(notes, A.track, sr, HumanizeParams{})});
        }

        std::fprintf(md, "| render | variant | cents RMS / med | jitter in→out | xcorr jitter in→out | shimmer in→out | vib depth in→out (c) | vib rate in→out | micro in→out (c) | drift err (c) | env corr | level dB | aper 0-2k in→out | aper 2-5k | aper 5-10k | rep 2-8k NCC>0.9 in→out | HF crest in→out | flux spikes (in=1%%) | flux med ratio |\n");
        std::fprintf(md, "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
        auto row = [&](const std::string& tag, const std::string& var, const Metrics& m) {
            std::fprintf(md, "| %s | %s | %s / %s | %s→%s | %s→%s | %s→%s | %s→%s | %s→%s | %s→%s | %s | %s | %s | %s→%s | %s→%s | %s→%s | %s→%s | %s→%s | %s | %s |\n",
                         tag.c_str(), var.c_str(), fmt(m.centsRms, "%.1f").c_str(), fmt(m.centsMed, "%.1f").c_str(), fmt(m.jitIn, "%.4f").c_str(),
                         fmt(m.jitOut, "%.4f").c_str(), fmt(m.xjIn, "%.4f").c_str(), fmt(m.xjOut, "%.4f").c_str(), fmt(m.shimIn).c_str(), fmt(m.shimOut).c_str(), fmt(m.vibIn, "%.1f").c_str(),
                         fmt(m.vibOut, "%.1f").c_str(), fmt(m.vibRateIn, "%.2f").c_str(), fmt(m.vibRateOut, "%.2f").c_str(),
                         fmt(m.microIn, "%.2f").c_str(), fmt(m.microOut, "%.2f").c_str(), fmt(m.driftErr, "%.1f").c_str(), fmt(m.envCorr).c_str(),
                         fmt(m.levelDb, "%.2f").c_str(), fmt(m.ap[0][0]).c_str(), fmt(m.ap[0][1]).c_str(), fmt(m.ap[1][0]).c_str(),
                         fmt(m.ap[1][1]).c_str(), fmt(m.ap[2][0]).c_str(), fmt(m.ap[2][1]).c_str(), fmt(m.repIn).c_str(), fmt(m.repOut).c_str(),
                         fmt(m.crestIn, "%.2f").c_str(), fmt(m.crestOut, "%.2f").c_str(), fmt(m.fluxSpikeOut, "%.3f").c_str(),
                         fmt(m.fluxMedRatio).c_str());
            std::fflush(md);
        };
        std::string correctNotes;
        for (const auto& job : jobs)
        {
            const bool isCorrect = job.tag.rfind("correct", 0) == 0;
            for (const auto& v : variants)
            {
                if (!wanted(v.name)) continue;
                if (isCorrect && v.name != "base") continue;
                const AudioBuffer out = renderHvda(in, A, job.pm, v);
                Analysis oa;
                const Metrics m = measure(A, monoMix(out), sr, job.pm, &oa);
                row(job.tag, v.name, m);
                if (renderAll) writeWavFile(outDir / (id + "__" + job.tag + "__" + v.name + ".wav"), out);
                if (isCorrect && v.name == "base")
                    correctNotes += "- " + job.tag + ": " + correctReport(A, notes, job.pm, &oa, sr);
                std::printf("%s %s %s done\n", id.c_str(), job.tag.c_str(), v.name.c_str());
            }
            if (wanted("signalsmith") && !isCorrect)
            {
                const AudioBuffer out = renderSignalsmith(in, job.pm);
                row(job.tag, "signalsmith", measure(A, monoMix(out), sr, job.pm));
                if (renderAll) writeWavFile(outDir / (id + "__" + job.tag + "__signalsmith.wav"), out);
            }
        }
        // Identity reference: the metrics' own floor (ratio-1 render is near-bit-exact).
        if (wanted("identity"))
            row("0c", "identity", measure(A, A.mono, sr, PitchMap{}));
        std::fprintf(md, "\n%s", correctNotes.c_str());
        std::fclose(md);
    }
    return 0;
}
