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

#include "SpikeMetrics.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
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

// ---- residual-excited PSOLA (task 6.10, Phase A spike) ----
//
// Whole-take LPC on the PitchMarks residual's conventions (pre-emphasis 0.97, 25 ms Hann window, one
// predictor per 5 ms on the global grid, 100 Hz Gaussian lag window, -90 dB white-noise floor, order
// 4 + sr/1000 = 48 at 44.1 kHz / 52 at 48 kHz), kept as REFLECTION coefficients. Between frame centres
// the reflection coefficients are interpolated linearly per sample (|k| < 1 is convex, so every
// interpolated filter is stable). Inverse filter = time-varying FIR lattice; re-filter = time-varying
// all-pole lattice with the same k(n), which is the exact inverse of the analysis lattice (identity
// round trip is at float rounding). The source's own k(n) re-filters the shifted excitation: the
// identity TimeMap makes output time = source time, so the envelope is time-aligned by construction.
struct ResidualOptions
{
    int order = 0;             ///< 0: PitchMarks' 4 + sr/1000
    bool interpolate = true;   ///< false: hold each frame's k for its hop (frame switching)
    bool formant = true;       ///< FormantCorrector after the re-filter (the production chain's stage)
    bool gainStage = true;     ///< smoothed voiced-level match after the re-filter
    int smoothFrames = 0;      ///< > 0: Hann-smooth each reflection coefficient over +/- this many 5 ms frames
};

struct LpcTrack
{
    int order = 0;
    int64_t hop = 1;
    std::vector<std::vector<double>> k; ///< reflection coefficients k[1..order] per frame (centre f * hop)
};

/// Levinson-Durbin returning reflection coefficients k[1..order] (k[0] unused), lattice convention
/// A_m(z) = A_{m-1}(z) + k_m z^-m A_{m-1}(1/z). Stops (remaining k = 0) when the error vanishes.
std::vector<double> reflection(const std::vector<double>& r, int order)
{
    std::vector<double> a(size_t(order) + 1, 0.0), tmp(a.size()), k(a.size(), 0.0);
    a[0] = 1.0;
    double err = r[0];
    if (err <= 0.0) return k;
    for (int i = 1; i <= order; ++i)
    {
        double acc = r[size_t(i)];
        for (int j = 1; j < i; ++j) acc += a[size_t(j)] * r[size_t(i - j)];
        const double ki = std::clamp(-acc / err, -0.9995, 0.9995);
        tmp = a;
        for (int j = 1; j < i; ++j) a[size_t(j)] = tmp[size_t(j)] + ki * tmp[size_t(i - j)];
        a[size_t(i)] = ki;
        k[size_t(i)] = ki;
        err *= (1.0 - ki * ki);
        if (err <= 0.0) break;
    }
    return k;
}

constexpr double kResPreEmphasis = 0.97;

LpcTrack lpcAnalyse(const std::vector<float>& mono, double sr, int order, int smoothFrames = 0)
{
    LpcTrack T;
    T.order = order > 0 ? order : 4 + int(std::lround(sr / 1000.0));
    T.hop = std::max<int64_t>(1, std::llround(0.005 * sr));
    const int64_t half = std::max<int64_t>(T.order + 1, std::llround(0.5 * 0.025 * sr));
    const int64_t n = int64_t(mono.size());
    std::vector<double> pre(static_cast<size_t>(n));
    for (int64_t i = 0; i < n; ++i) pre[size_t(i)] = double(mono[size_t(i)]) - (i > 0 ? kResPreEmphasis * mono[size_t(i - 1)] : 0.0);
    std::vector<double> lagWin(size_t(T.order) + 1), r(lagWin.size()), w;
    for (int lag = 0; lag <= T.order; ++lag)
    {
        const double a = 2.0 * M_PI * 100.0 * lag / sr;
        lagWin[size_t(lag)] = std::exp(-0.5 * a * a);
    }
    const int64_t frames = n / T.hop + 2;
    T.k.resize(size_t(frames));
    for (int64_t f = 0; f < frames; ++f)
    {
        const int64_t c = f * T.hop, lo = std::max<int64_t>(0, c - half), hi = std::min(n, c + half);
        if (hi - lo <= T.order) { T.k[size_t(f)].assign(size_t(T.order) + 1, 0.0); continue; }
        w.resize(size_t(hi - lo));
        for (int64_t i = lo; i < hi; ++i) w[size_t(i - lo)] = pre[size_t(i)] * (0.5 + 0.5 * std::cos(M_PI * double(i - c) / double(half)));
        for (int lag = 0; lag <= T.order; ++lag)
        {
            double acc = 0;
            for (size_t i = size_t(lag); i < w.size(); ++i) acc += w[i] * w[i - size_t(lag)];
            r[size_t(lag)] = acc * lagWin[size_t(lag)];
        }
        r[0] *= 1.0 + 1e-9;
        T.k[size_t(f)] = reflection(r, T.order);
    }
    if (smoothFrames > 0) // convex combination of stable lattices: still |k| < 1
    {
        const auto raw = T.k;
        for (int64_t f = 0; f < frames; ++f)
            for (int m = 1; m <= T.order; ++m)
            {
                double s = 0, wsum = 0;
                for (int d = -smoothFrames; d <= smoothFrames; ++d)
                {
                    const int64_t q = f + d;
                    if (q < 0 || q >= frames) continue;
                    const double w = 0.5 + 0.5 * std::cos(M_PI * d / double(smoothFrames + 1));
                    s += w * raw[size_t(q)][size_t(m)];
                    wsum += w;
                }
                T.k[size_t(f)][size_t(m)] = s / wsum;
            }
    }
    return T;
}

/// k(n) into kk[1..order].
void kAt(const LpcTrack& T, int64_t n, bool interp, std::vector<double>& kk)
{
    const int64_t f = n / T.hop;
    const auto& a = T.k[size_t(std::min<int64_t>(f, int64_t(T.k.size()) - 1))];
    if (!interp) { kk = a; return; }
    const auto& b = T.k[size_t(std::min<int64_t>(f + 1, int64_t(T.k.size()) - 1))];
    const double al = double(n - f * T.hop) / double(T.hop);
    for (int m = 1; m <= T.order; ++m) kk[size_t(m)] = (1 - al) * a[size_t(m)] + al * b[size_t(m)];
}

/// Pre-emphasis then the time-varying FIR lattice: excitation e(n).
std::vector<float> inverseFilter(const std::vector<float>& x, const LpcTrack& T, bool interp)
{
    std::vector<float> e(x.size());
    std::vector<double> b(size_t(T.order), 0.0), kk(size_t(T.order) + 1);
    double xPrev = 0;
    for (size_t n = 0; n < x.size(); ++n)
    {
        kAt(T, int64_t(n), interp, kk);
        const double in = double(x[n]) - kResPreEmphasis * xPrev;
        xPrev = x[n];
        double f = in, newb = in;
        for (int m = 1; m <= T.order; ++m)
        {
            const double old = b[size_t(m - 1)];
            b[size_t(m - 1)] = newb;
            const double fm = f + kk[size_t(m)] * old;
            newb = kk[size_t(m)] * f + old;
            f = fm;
        }
        e[n] = float(f);
    }
    return e;
}

/// Time-varying all-pole lattice (same k(n)) then de-emphasis: the exact inverse of inverseFilter.
std::vector<float> synthFilter(const std::vector<float>& e, const LpcTrack& T, bool interp)
{
    std::vector<float> y(e.size());
    std::vector<double> b(size_t(T.order), 0.0), kk(size_t(T.order) + 1);
    double yPrev = 0;
    for (size_t n = 0; n < e.size(); ++n)
    {
        kAt(T, int64_t(n), interp, kk);
        double f = e[n];
        for (int m = T.order; m >= 1; --m)
        {
            f -= kk[size_t(m)] * b[size_t(m - 1)];
            if (m < T.order) b[size_t(m)] = kk[size_t(m)] * f + b[size_t(m - 1)];
        }
        b[0] = f;
        const double out = f + kResPreEmphasis * yPrev;
        yPrev = out;
        y[n] = float(out);
    }
    return y;
}

/// SNR (dB) of synth(inverse(x)) against x: the lattice pair's identity floor.
double latticeIdentitySnr(const std::vector<float>& x, const LpcTrack& T, bool interp)
{
    const auto y = synthFilter(inverseFilter(x, T, interp), T, interp);
    double s = 0, d = 0;
    for (size_t i = 0; i < x.size(); ++i) { s += double(x[i]) * x[i]; d += (double(y[i]) - x[i]) * (double(y[i]) - x[i]); }
    return 10 * std::log10((s + 1e-30) / (d + 1e-30));
}

/// Residual-excited PSOLA render. `prod` is the production render of the same inputs: its untouched
/// samples (bit-identical to the source) define where Rule #1 requires the source, so the segment
/// handling is exactly production's (rigid Breath / Unvoiced / Silence copied, 5 ms join zones).
AudioBuffer renderResidual(const AudioBuffer& in, const Analysis& A, const PitchMap& pm, const ResidualOptions& o,
                           const AudioBuffer& prod, double* gainDbMedian = nullptr)
{
    const double sr = in.sampleRate;
    const LpcTrack T = lpcAnalyse(A.mono, sr, o.order, o.smoothFrames);
    AudioBuffer exc = in;
    for (auto& ch : exc.data) ch = inverseFilter(ch, T, o.interpolate);
    GrainEngine eng(sr);
    TimeMap id;
    AudioBuffer shiftedExc;
    eng.process(exc, A.marks, A.segs, pm, id, shiftedExc, 0, eng.outputLength(exc, A.segs, pm, id));
    AudioBuffer y = shiftedExc;
    for (auto& ch : y.data) ch = synthFilter(ch, T, o.interpolate);
    const size_t n = std::min(y.frames(), in.frames());

    // Touched samples: every sample of a segment production changed anywhere, plus any other sample
    // production changed (the join zones inside rigid neighbours).
    std::vector<char> diff(n, 0), touched(n, 0), shiftSeg(n, 0);
    for (size_t i = 0; i < n; ++i)
        for (size_t c = 0; c < in.data.size(); ++c)
            if (prod.data[c][i] != in.data[c][i]) { diff[i] = 1; break; }
    for (const auto& s : A.segs)
    {
        const size_t a = size_t(std::clamp<int64_t>(s.start, 0, int64_t(n))), b = size_t(std::clamp<int64_t>(s.end, 0, int64_t(n)));
        bool any = false;
        for (size_t i = a; i < b && !any; ++i) any = diff[i];
        if (any && (s.cls == SegmentClass::Voiced || s.cls == SegmentClass::Creak))
            for (size_t i = a; i < b; ++i) shiftSeg[i] = 1;
    }
    for (size_t i = 0; i < n; ++i) touched[i] = shiftSeg[i] || diff[i];

    // Gain staging: g = sqrt(smoothed source energy / smoothed output energy) over touched samples,
    // 5 ms frames, Hann-smoothed over +/- 50 ms, clamped to +/- 6 dB, linear between frame centres.
    std::vector<double> g(n, 1.0);
    if (o.gainStage)
    {
        const int64_t hop = int64_t(std::llround(0.005 * sr));
        const size_t F = n / size_t(hop) + 1;
        std::vector<double> es(F, 0), eo(F, 0);
        for (size_t i = 0; i < n; ++i)
            if (touched[i])
                for (size_t c = 0; c < in.data.size(); ++c)
                {
                    es[i / size_t(hop)] += double(in.data[c][i]) * in.data[c][i];
                    eo[i / size_t(hop)] += double(y.data[c][i]) * y.data[c][i];
                }
        const int K = 10; // +/- 50 ms
        std::vector<double> gf(F, 1.0), dbs;
        for (size_t f = 0; f < F; ++f)
        {
            double s = 0, t = 0;
            for (int d = -K; d <= K; ++d)
            {
                const long q = long(f) + d;
                if (q < 0 || q >= long(F)) continue;
                const double wgt = 0.5 + 0.5 * std::cos(M_PI * d / double(K + 1));
                s += wgt * es[size_t(q)];
                t += wgt * eo[size_t(q)];
            }
            if (s > 1e-12 && t > 1e-12) gf[f] = std::clamp(std::sqrt(s / t), 0.5, 2.0);
            if (eo[f] > 0) dbs.push_back(20 * std::log10(gf[f]));
        }
        if (gainDbMedian) *gainDbMedian = median(dbs);
        for (size_t i = 0; i < n; ++i)
        {
            // frame f covers [f*hop, (f+1)*hop); interpolate between frame midpoints
            const double pos = (double(i) - 0.5 * double(hop)) / double(hop);
            const long f0 = long(std::floor(pos));
            const double al = pos - double(f0);
            const double a = gf[size_t(std::clamp<long>(f0, 0, long(F) - 1))], b = gf[size_t(std::clamp<long>(f0 + 1, 0, long(F) - 1))];
            g[i] = (1 - al) * a + al * b;
        }
    }

    // Rule #1 composite: shifted segments take the residual path; untouched samples are the source,
    // bit for bit; production's join zones inside rigid neighbours blend residual -> source linearly
    // across the zone (the source end reaches exactly the source at the first untouched sample).
    AudioBuffer out = in;
    out.data.resize(in.data.size());
    for (size_t i = 0; i < n;)
    {
        if (!touched[i]) { ++i; continue; }
        if (shiftSeg[i])
        {
            for (size_t c = 0; c < in.data.size(); ++c) out.data[c][i] = float(g[i] * y.data[c][i]);
            ++i;
            continue;
        }
        size_t j = i;
        while (j < n && touched[j] && !shiftSeg[j]) ++j;
        const bool left = i > 0 && shiftSeg[i - 1], right = j < n && shiftSeg[j];
        const double L = double(j - i + 1);
        for (size_t t = i; t < j; ++t)
        {
            const double wl = left ? 1.0 - double(t - i + 1) / L : 0.0, wr = right ? double(t - i + 1) / L : 0.0;
            const double w = std::max(wl, wr);
            for (size_t c = 0; c < in.data.size(); ++c)
                out.data[c][t] = float(w * g[t] * y.data[c][t] + (1 - w) * in.data[c][t]);
        }
        i = j;
    }
    if (o.formant) FormantCorrector(sr).apply(in, out, A.track, pm, A.segs, PitchMap{});
    return out;
}

/// Blind pair: X1/X2 in a seed-chosen order, both matched to the source's integrated loudness (peaks
/// kept under 0.98 by lowering the common target), with key.json. The m0_v2 convention.
void writeBlindPair(const fs::path& dir, AudioBuffer a, AudioBuffer b, const AudioBuffer& ref, const std::string& nameA,
                    const std::string& nameB, uint32_t seed)
{
    auto peak = [](const AudioBuffer& x) {
        float p = 0;
        for (const auto& ch : x.data) for (float v : ch) p = std::max(p, std::fabs(v));
        return p;
    };
    auto gain = [](AudioBuffer& x, double db) {
        const float k = float(std::pow(10.0, db / 20.0));
        for (auto& ch : x.data) for (float& v : ch) v *= k;
    };
    const double la = spike::integratedLoudnessLufs(a), lb = spike::integratedLoudnessLufs(b), lr = spike::integratedLoudnessLufs(ref);
    double target = std::isfinite(lr) ? lr : la;
    const double over = std::max(20 * std::log10(std::max(peak(a), 1e-9f) / 0.98) + (target - la),
                                 20 * std::log10(std::max(peak(b), 1e-9f) / 0.98) + (target - lb));
    if (over > 0) target -= over;
    gain(a, target - la);
    gain(b, target - lb);
    const double ma = spike::integratedLoudnessLufs(a), mb = spike::integratedLoudnessLufs(b);
    std::mt19937 rng(seed);
    const bool swap = (rng() & 1u) != 0;
    fs::create_directories(dir);
    writeWav((dir / "X1.wav").string(), swap ? b : a, 24);
    writeWav((dir / "X2.wav").string(), swap ? a : b, 24);
    std::FILE* k = std::fopen((dir / "key.json").string().c_str(), "w");
    std::fprintf(k,
                 "{\n  \"seed\": %u,\n  \"X1\": \"%s\",\n  \"X2\": \"%s\",\n  \"target_lufs\": %g,\n  \"lufs_%s_before\": %g,\n"
                 "  \"lufs_%s_before\": %g,\n  \"lufs_X_difference_lu\": %g,\n  \"gain_db_%s\": %g,\n  \"gain_db_%s\": %g,\n"
                 "  \"loudness\": \"ITU-R BS.1770-4 K-weighted integrated loudness with gating, matched to the original; tolerance 0.5 LU\",\n"
                 "  \"warning\": \"local listening key; never commit\"\n}\n",
                 seed, (swap ? nameB : nameA).c_str(), (swap ? nameA : nameB).c_str(), target, nameA.c_str(), la, nameB.c_str(), lb,
                 std::fabs(ma - mb), nameA.c_str(), target - la, nameB.c_str(), target - lb);
    std::fclose(k);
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

// ---- task 6.10: --engine=residual (production vs residual-excited PSOLA at +/-200 c, gate summary) ----
struct Col
{
    const char* name;
    const char* fmtS;
    std::function<double(const Metrics&)> in, out;
    bool absValue; ///< excess = |out| (cents, drift, level): the input's own value is 0 by definition
};

std::vector<Col> gateColumns()
{
    auto zero = [](const Metrics&) { return 0.0; };
    return {
        {"cents RMS", "%.1f", zero, [](const Metrics& m) { return m.centsRms; }, true},
        {"cents median", "%.1f", zero, [](const Metrics& m) { return m.centsMed; }, true},
        {"xcorr jitter", "%.4f", [](const Metrics& m) { return m.xjIn; }, [](const Metrics& m) { return m.xjOut; }, false},
        {"shimmer", "%.3f", [](const Metrics& m) { return m.shimIn; }, [](const Metrics& m) { return m.shimOut; }, false},
        {"drift err (c)", "%.1f", zero, [](const Metrics& m) { return m.driftErr; }, true},
        {"level dB", "%.2f", zero, [](const Metrics& m) { return m.levelDb; }, true},
        {"aper 0-2k", "%.3f", [](const Metrics& m) { return m.ap[0][0]; }, [](const Metrics& m) { return m.ap[0][1]; }, false},
        {"aper 2-5k", "%.3f", [](const Metrics& m) { return m.ap[1][0]; }, [](const Metrics& m) { return m.ap[1][1]; }, false},
        {"aper 5-10k", "%.3f", [](const Metrics& m) { return m.ap[2][0]; }, [](const Metrics& m) { return m.ap[2][1]; }, false},
        {"rep 2-8k", "%.3f", [](const Metrics& m) { return m.repIn; }, [](const Metrics& m) { return m.repOut; }, false},
        {"HF crest", "%.2f", [](const Metrics& m) { return m.crestIn; }, [](const Metrics& m) { return m.crestOut; }, false},
        // input flux-spike rate is 1 % by construction (threshold = the input's 99th percentile)
        {"flux spikes", "%.3f", [](const Metrics&) { return 0.01; }, [](const Metrics& m) { return m.fluxSpikeOut; }, false},
    };
}

double excessOf(const Col& c, const Metrics& m) { return c.absValue ? std::fabs(c.out(m)) : c.out(m) - c.in(m); }

int runResidual(const std::vector<std::string>& paths, const fs::path& outDir, const std::string& only, const std::string& varSel,
                double seconds, bool renderAll)
{
    struct RV { std::string name, what; ResidualOptions o; };
    std::vector<RV> rvs;
    rvs.push_back({"resid", "residual PSOLA: order 4+sr/1000, interpolated reflection coefficients, FormantCorrector, gain staging", {}});
    { RV v{"resid_o24", "order 24", {}}; v.o.order = 24; rvs.push_back(v); }
    { RV v{"resid_o80", "order 80", {}}; v.o.order = 80; rvs.push_back(v); }
    { RV v{"resid_hold", "frame-switched envelope (k held per 5 ms hop)", {}}; v.o.interpolate = false; rvs.push_back(v); }
    { RV v{"resid_nofc", "FormantCorrector skipped", {}}; v.o.formant = false; rvs.push_back(v); }
    { RV v{"resid_nogain", "gain staging off", {}}; v.o.gainStage = false; rvs.push_back(v); }
    { RV v{"resid_smooth", "reflection coefficients Hann-smoothed over +/- 4 frames (+/- 20 ms)", {}}; v.o.smoothFrames = 4; rvs.push_back(v); }
    { RV v{"resid_o24s", "order 24 and +/- 4-frame smoothing", {}}; v.o.order = 24; v.o.smoothFrames = 4; rvs.push_back(v); }
    auto wanted = [&](const std::string& n) {
        return varSel.empty() ? n == "resid" : ("," + varSel + ",").find("," + n + ",") != std::string::npos;
    };
    struct Dir { std::string tag, file; float cents; };
    const Dir dirs[2] = {{"+200c", "p200", 200.f}, {"-200c", "m200", -200.f}};
    // res[engine][dir] = per-take metrics (in take order)
    std::map<std::string, std::map<std::string, std::vector<Metrics>>> res;
    std::vector<std::string> ids;
    std::FILE* md = std::fopen((outDir / "residual_takes.md").string().c_str(), "w");
    for (size_t pi = 0; pi < paths.size(); ++pi)
    {
        char idb[8];
        std::snprintf(idb, sizeof idb, "p%02zu", pi + 1);
        const std::string id = idb;
        if (!only.empty() && ("," + only + ",").find("," + id + ",") == std::string::npos) continue;
        if (!fs::exists(paths[pi])) { std::printf("%s: missing\n", id.c_str()); continue; }
        ids.push_back(id);
        const AudioBuffer in = loadExcerpt(paths[pi], seconds);
        const double sr = in.sampleRate;
        const Analysis A = analyse(monoMix(in), sr);
        const LpcTrack T = lpcAnalyse(A.mono, sr, 0);
        std::fprintf(md, "\n## %s (%.1f s, %.0f Hz, %d ch, LPC order %d, hop %lld)\n\n", id.c_str(), double(in.frames()) / sr, sr, in.channels,
                     T.order, (long long)T.hop);
        std::fprintf(md, "- lattice identity round trip (no PSOLA) SNR: interpolated %.1f dB, frame-switched %.1f dB\n\n",
                     latticeIdentitySnr(A.mono, T, true), latticeIdentitySnr(A.mono, T, false));
        std::fprintf(md, "| render | engine | cents RMS / med | xcorr jitter in→out | shimmer in→out | drift err (c) | level dB | aper 0-2k in→out | aper 2-5k | aper 5-10k | rep 2-8k in→out | HF crest in→out | flux spikes | stage gain dB (median) | peak |\n");
        std::fprintf(md, "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
        if (renderAll) writeWavFile(outDir / (id + "_orig.wav"), in);
        std::printf("%s analysed (order %d)\n", id.c_str(), T.order);
        for (int d = 0; d < 2; ++d)
        {
            const PitchMap pm{{{0, dirs[d].cents}}};
            auto row = [&](const std::string& eng, const Metrics& m, double gdb, const AudioBuffer& b) {
                float pk = 0;
                for (const auto& ch : b.data) for (float v : ch) pk = std::max(pk, std::fabs(v));
                std::fprintf(md, "| %s | %s | %s / %s | %s→%s | %s→%s | %s | %s | %s→%s | %s→%s | %s→%s | %s→%s | %s→%s | %s | %s | %.2f |\n",
                             dirs[d].tag.c_str(), eng.c_str(), fmt(m.centsRms, "%.1f").c_str(), fmt(m.centsMed, "%.1f").c_str(),
                             fmt(m.xjIn, "%.4f").c_str(), fmt(m.xjOut, "%.4f").c_str(), fmt(m.shimIn).c_str(), fmt(m.shimOut).c_str(),
                             fmt(m.driftErr, "%.1f").c_str(), fmt(m.levelDb, "%.2f").c_str(), fmt(m.ap[0][0]).c_str(), fmt(m.ap[0][1]).c_str(),
                             fmt(m.ap[1][0]).c_str(), fmt(m.ap[1][1]).c_str(), fmt(m.ap[2][0]).c_str(), fmt(m.ap[2][1]).c_str(),
                             fmt(m.repIn).c_str(), fmt(m.repOut).c_str(), fmt(m.crestIn, "%.2f").c_str(), fmt(m.crestOut, "%.2f").c_str(),
                             fmt(m.fluxSpikeOut, "%.3f").c_str(), fmt(gdb, "%.2f").c_str(), double(pk));
                std::fflush(md);
            };
            const AudioBuffer prod = renderHvda(in, A, pm, Variant{"base", "", {}, true});
            const Metrics mp = measure(A, monoMix(prod), sr, pm);
            res["prod"][dirs[d].tag].push_back(mp);
            row("prod", mp, NAN, prod);
            if (renderAll) writeWavFile(outDir / (id + "_" + dirs[d].file + "_prod.wav"), prod);
            for (const auto& v : rvs)
            {
                if (!wanted(v.name)) continue;
                double gdb = NAN;
                const AudioBuffer out = renderResidual(in, A, pm, v.o, prod, &gdb);
                const Metrics m = measure(A, monoMix(out), sr, pm);
                res[v.name][dirs[d].tag].push_back(m);
                row(v.name, m, gdb, out);
                if (renderAll) writeWavFile(outDir / (id + "_" + dirs[d].file + "_" + v.name + ".wav"), out);
                if (renderAll && v.name == "resid")
                    writeBlindPair(outDir / "blind" / (id + "_" + dirs[d].file), prod, out, in, "prod", "resid",
                                   uint32_t(6100 + 10 * (pi + 1) + size_t(d)));
                std::printf("%s %s %s done\n", id.c_str(), dirs[d].tag.c_str(), v.name.c_str());
            }
        }
    }
    std::fclose(md);
    if (ids.empty()) return 1;

    // ---- summary: 6.9-format tables (in -> prod -> engine per take), mean excess, gate arithmetic ----
    std::FILE* sm = std::fopen((outDir / "residual_summary.md").string().c_str(), "w");
    const auto cols = gateColumns();
    auto meanEx = [&](const std::string& eng, const std::string& tag, const Col& c) {
        std::vector<double> v;
        for (const auto& m : res[eng][tag]) v.push_back(excessOf(c, m));
        return mean(v);
    };
    for (const auto& kv : res)
    {
        const std::string& eng = kv.first;
        if (eng == "prod") continue;
        std::fprintf(sm, "\n# %s vs prod (takes:", eng.c_str());
        for (const auto& i : ids) std::fprintf(sm, " %s", i.c_str());
        std::fprintf(sm, ")\n");
        for (const auto& dir : dirs)
        {
            std::fprintf(sm, "\n## %s: cells in → prod → %s\n\n| metric |", dir.tag.c_str(), eng.c_str());
            for (const auto& i : ids) std::fprintf(sm, " %s |", i.c_str());
            std::fprintf(sm, " mean excess prod | mean excess %s | change of abs excess |\n|---|", eng.c_str());
            for (size_t i = 0; i < ids.size(); ++i) std::fprintf(sm, "---|");
            std::fprintf(sm, "---|---|---|\n");
            for (const auto& c : cols)
            {
                std::fprintf(sm, "| %s |", c.name);
                for (size_t t = 0; t < ids.size(); ++t)
                {
                    const Metrics& a = res["prod"][dir.tag][t];
                    const Metrics& b = res[eng][dir.tag][t];
                    if (c.absValue) std::fprintf(sm, " %s → %s |", fmt(c.out(a), c.fmtS).c_str(), fmt(c.out(b), c.fmtS).c_str());
                    else std::fprintf(sm, " %s → %s → %s |", fmt(c.in(a), c.fmtS).c_str(), fmt(c.out(a), c.fmtS).c_str(), fmt(c.out(b), c.fmtS).c_str());
                }
                const double ep = meanEx("prod", dir.tag, c), er = meanEx(eng, dir.tag, c);
                std::fprintf(sm, " %+.4f | %+.4f | %s |\n", ep, er,
                             std::fabs(ep) > 0 ? fmt(100.0 * (std::fabs(er) - std::fabs(ep)) / std::fabs(ep), "%+.0f %%").c_str() : "n/a");
            }
        }
        // Gate.
        std::fprintf(sm, "\n## Gate (%s)\n\n", eng.c_str());
        bool go = true;
        const char* heads[3] = {"xcorr jitter", "aper 0-2k", "HF crest"};
        double falls[3] = {NAN, NAN, NAN};
        for (int h = 0; h < 3; ++h)
            for (const auto& c : cols)
                if (std::string(c.name) == heads[h])
                {
                    const double ep = meanEx("prod", "-200c", c), er = meanEx(eng, "-200c", c);
                    falls[h] = 100.0 * (1.0 - er / ep);
                    const bool ok = falls[h] >= 40.0;
                    go = go && ok;
                    std::fprintf(sm, "- −200 c %s: excess prod %+.4f, %s %+.4f, fall = 1 − (%.4f / %.4f) = %.1f %% (need ≥ 40 %%): %s\n", heads[h], ep,
                                 eng.c_str(), er, er, ep, falls[h], ok ? "pass" : "FAIL");
                }
        for (const auto& c : cols)
        {
            const double ep = meanEx("prod", "+200c", c), er = meanEx(eng, "+200c", c);
            const double allowed = std::fabs(ep) * 1.10;
            const bool ok = std::fabs(er) <= allowed + 1e-12;
            go = go && ok;
            std::fprintf(sm, "- +200 c %s: |mean excess| prod %.4f, %s %.4f (limit %.4f): %s\n", c.name, std::fabs(ep), eng.c_str(), std::fabs(er),
                         allowed, ok ? "pass" : "REGRESS");
        }
        for (const auto& dir : dirs)
            for (size_t t = 0; t < ids.size(); ++t)
            {
                const Metrics& a = res["prod"][dir.tag][t];
                const Metrics& b = res[eng][dir.tag][t];
                const bool okC = b.centsRms - a.centsRms <= 1.0, okL = std::fabs(b.levelDb) <= 0.5, okF = b.fluxSpikeOut <= 0.02;
                go = go && okC && okL && okF;
                std::fprintf(sm, "- %s %s: cents RMS %.1f → %.1f (%s), level %.2f dB (%s), flux spikes %.1f %% (prod %.1f %%) (%s)\n", dir.tag.c_str(),
                             ids[t].c_str(), a.centsRms, b.centsRms, okC ? "ok" : "FAIL", b.levelDb, okL ? "ok" : "FAIL", 100 * b.fluxSpikeOut,
                             100 * a.fluxSpikeOut, okF ? "ok" : "FAIL: above 2x the input rate");
            }
        std::fprintf(sm, "\n**%s: %s** (−200 c excess falls: xcorr jitter %.1f %%, aper 0-2k %.1f %%, HF crest %.1f %%)\n", eng.c_str(),
                     go ? "GO" : "NO-GO", falls[0], falls[1], falls[2]);
        std::printf("%s: %s (falls %.1f / %.1f / %.1f %%)\n", eng.c_str(), go ? "GO" : "NO-GO", falls[0], falls[1], falls[2]);
    }
    std::fclose(sm);
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    std::string list = "tools/spike/preview_inputs.local.txt", outName = "diag_v6", only, varSel;
    double seconds = 30.0;
    bool renderAll = true;
    std::string engine = "grain";
    bool makeSynth = false;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a.rfind("--list=", 0) == 0) list = a.substr(7);
        else if (a.rfind("--out=", 0) == 0) outName = a.substr(6);
        else if (a.rfind("--seconds=", 0) == 0) seconds = std::stod(a.substr(10));
        else if (a.rfind("--ids=", 0) == 0) only = a.substr(6);
        else if (a.rfind("--variants=", 0) == 0) varSel = a.substr(11);
        else if (a == "--no-wav") renderAll = false;
        else if (a.rfind("--engine=", 0) == 0) engine = a.substr(9);
        else if (a == "--make-synth") makeSynth = true;
        else { std::fprintf(stderr, "usage: hvda_humanize [--list=f] [--out=diag_v6] [--seconds=30] [--ids=p01,p02] [--variants=a,b] [--no-wav] [--engine=grain|residual] [--make-synth]\n"); return 2; }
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

    if (makeSynth)
    {
        // Synthetic control for the residual hypothesis: a fixed all-pole vowel (/a/: five 2-pole
        // resonators) driven by a glottal-tilted pulse train with 1 % period jitter, 5 % shimmer and
        // 5.5 Hz / 30 c vibrato around 150 Hz (s01) and 300 Hz (s02); s03/s04 add -30 dB aspiration
        // noise. 0.3 s silence, 6 s voiced with 50 ms fades, 0.3 s silence. Deterministic (seeded).
        const double sr = 48000;
        std::ofstream lf((outDir / "synth_list.txt").string());
        const struct { const char* name; double f0, noise; } cfg[4] = {
            {"s01_150hz_clean", 150, 0}, {"s02_300hz_clean", 300, 0}, {"s03_150hz_breathy", 150, 0.03}, {"s04_300hz_breathy", 300, 0.03}};
        for (const auto& c : cfg)
        {
            std::mt19937 rng(1234);
            std::normal_distribution<double> nd(0, 1);
            const size_t lead = size_t(0.3 * sr), body = size_t(6.0 * sr), n = lead * 2 + body;
            std::vector<double> src(n, 0.0);
            double next = double(lead);
            while (next < double(lead + body))
            {
                const double t = (next - double(lead)) / sr;
                src[size_t(next)] += 1.0 + 0.05 * nd(rng);
                const double f = c.f0 * std::exp2(30.0 * std::sin(2 * M_PI * 5.5 * t) / 1200.0);
                next += sr / f * (1.0 + 0.01 * nd(rng));
            }
            // glottal tilt: two one-pole lowpasses at 0.95; aspiration noise added after
            for (int pass = 0; pass < 2; ++pass) { double y = 0; for (auto& v : src) { y = 0.95 * y + v; v = y; } }
            double peak = 0;
            for (double v : src) peak = std::max(peak, std::fabs(v));
            for (size_t i = lead; i < lead + body; ++i) src[i] = src[i] / peak + c.noise * nd(rng);
            const double F[5][2] = {{700, 80}, {1220, 90}, {2600, 120}, {3300, 150}, {4200, 200}};
            for (const auto& fb : F)
            {
                const double r = std::exp(-M_PI * fb[1] / sr), a1 = -2 * r * std::cos(2 * M_PI * fb[0] / sr), a2 = r * r;
                double y1 = 0, y2 = 0;
                for (auto& v : src) { const double y = (1 + a1 + a2) * v - a1 * y1 - a2 * y2; y2 = y1; y1 = y; v = y; }
            }
            AudioBuffer b;
            b.sampleRate = sr;
            b.channels = 1;
            b.data.assign(1, std::vector<float>(n, 0.f));
            double pk = 0;
            for (double v : src) pk = std::max(pk, std::fabs(v));
            const size_t fade = size_t(0.05 * sr);
            for (size_t i = lead; i < lead + body; ++i)
            {
                const size_t k = std::min(i - lead, lead + body - 1 - i);
                const double w = k < fade ? 0.5 - 0.5 * std::cos(M_PI * double(k) / double(fade)) : 1.0;
                b.data[0][i] = float(0.5 * w * src[i] / pk);
            }
            const fs::path p = fs::absolute(outDir / (std::string(c.name) + ".wav"));
            writeWavFile(p, b);
            lf << p.string() << "\n";
        }
        std::printf("wrote %s\n", (outDir / "synth_list.txt").string().c_str());
        return 0;
    }
    if (engine == "residual") return runResidual(paths, outDir, only, varSel, seconds, renderAll);
    if (engine != "grain") { std::fprintf(stderr, "--engine takes grain or residual\n"); return 2; }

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
