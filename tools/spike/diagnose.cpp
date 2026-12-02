// Real-voice artifact diagnostics: objective metrics on the analysis + engine, and isolation renders
// (each at one pitch offset) that switch off one suspect at a time, plus a Signalsmith-stretch reference.
// Offline tool; allocation and I/O are fine here. Reads the anonymised preview excerpts
// (tools/spike/out/preview/pNN__orig.wav); writes only under tools/spike/out/diag/.
#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <signalsmith-stretch/signalsmith-stretch.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace hvda;

namespace
{
bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

const char* className(SegmentClass c)
{
    switch (c)
    {
        case SegmentClass::Silence: return "Silence";
        case SegmentClass::Breath: return "Breath";
        case SegmentClass::Unvoiced: return "Unvoiced";
        case SegmentClass::Voiced: return "Voiced";
        case SegmentClass::Creak: return "Creak";
    }
    return "?";
}

double pct(std::vector<double> v, double p)
{
    if (v.empty()) return NAN;
    std::sort(v.begin(), v.end());
    const double idx = p / 100.0 * double(v.size() - 1);
    const size_t i = size_t(std::floor(idx));
    const double f = idx - double(i);
    return i + 1 < v.size() ? v[i] * (1 - f) + v[i + 1] * f : v[i];
}

double fracAbove(const std::vector<double>& v, double thr)
{
    if (v.empty()) return NAN;
    size_t c = 0;
    for (double x : v) c += std::fabs(x) > thr;
    return double(c) / double(v.size());
}

std::vector<float> midOf(const AudioBuffer& b)
{
    std::vector<float> m(b.frames(), 0.f);
    for (size_t i = 0; i < m.size(); ++i)
    {
        double s = 0;
        for (const auto& ch : b.data) s += ch[i];
        m[i] = float(s / double(b.data.size()));
    }
    return m;
}

struct Analysis
{
    PitchTrack track;
    std::vector<Segment> segs;
    PitchMarks marks;
    std::vector<PitchMarkRunInfo> runs;
};

SegmentClass classAt(const std::vector<Segment>& segs, int64_t p)
{
    auto it = std::upper_bound(segs.begin(), segs.end(), p, [](int64_t v, const Segment& s) { return v < s.start; });
    return it == segs.begin() ? SegmentClass::Silence : (it - 1)->cls;
}

/// Distance (samples) from p to the nearest boundary of its own segment.
int64_t edgeDist(const std::vector<Segment>& segs, int64_t p)
{
    auto it = std::upper_bound(segs.begin(), segs.end(), p, [](int64_t v, const Segment& s) { return v < s.start; });
    if (it == segs.begin()) return 0;
    --it;
    return std::min(p - it->start, it->end - p);
}

double nearestVoicedHz(const PitchTrack& tr, int64_t p, double reachSec)
{
    double hz = tr.hzAt(p);
    if (hz > 0) return hz;
    if (tr.frames.empty()) return 0;
    const int64_t reach = int64_t(reachSec * tr.sampleRate);
    const int64_t i0 = std::clamp<int64_t>((p - tr.frames.front().samplePos) / tr.hop, 0, int64_t(tr.frames.size()) - 1);
    const int64_t maxK = reach / tr.hop + 1;
    for (int64_t k = 0; k <= maxK; ++k)
        for (int64_t s : {i0 - k, i0 + k})
            if (s >= 0 && s < int64_t(tr.frames.size()) && tr.frames[size_t(s)].voiced) return tr.frames[size_t(s)].hz;
    return 0;
}

// ---- mark-consistency: how well a grain from mark i+1 fits at mark i (what duplication relies on) ----
struct Consistency
{
    std::vector<double> offFrac;  ///< best alignment offset / period (0 = marks at the same glottal phase)
    std::vector<double> nccAtMark; ///< normalised correlation of consecutive periods aligned on the marks
    std::vector<double> nccBest;   ///< ... at the best offset
};

Consistency markConsistency(const std::vector<float>& x, const std::vector<int64_t>& m, const std::vector<Segment>& segs,
                            int64_t maxP)
{
    Consistency c;
    const auto n = int64_t(x.size());
    for (size_t i = 0; i + 1 < m.size(); ++i)
    {
        if (classAt(segs, m[i]) != SegmentClass::Voiced || classAt(segs, m[i + 1]) != SegmentClass::Voiced) continue;
        const int64_t P = m[i + 1] - m[i];
        if (P < 8 || P > maxP) continue; // > maxP: not a voice period (creak/gap); also bounds the cost
        const int64_t half = P / 2, maxOff = P / 3;
        std::vector<double> win(size_t(2 * half));
        for (int64_t t = -half; t < half; ++t) win[size_t(t + half)] = 0.5 + 0.5 * std::cos(M_PI * double(t) / double(half));
        if (m[i] - half - maxOff < 0 || m[i + 1] + half + maxOff >= n) continue;
        const auto ncc = [&](int64_t off) {
            double xy = 0, xx = 0, yy = 0;
            for (int64_t t = -half; t < half; ++t)
            {
                const double w = win[size_t(t + half)];
                const double a = x[size_t(m[i] + t)] * w, b = x[size_t(m[i + 1] + t + off)] * w;
                xy += a * b; xx += a * a; yy += b * b;
            }
            return (xx > 0 && yy > 0) ? xy / std::sqrt(xx * yy) : 0.0;
        };
        const double r0 = ncc(0);
        double best = r0;
        int64_t bo = 0;
        for (int64_t o = -maxOff; o <= maxOff; ++o)
        {
            const double r = ncc(o);
            if (r > best) best = r, bo = o;
        }
        if (best < 0.5) continue; // not a periodic pair (noise inside a Voiced label): not a mark question
        c.offFrac.push_back(double(bo) / double(P));
        c.nccAtMark.push_back(r0);
        c.nccBest.push_back(best);
    }
    return c;
}

// ---- signal metrics over voiced frames ----
struct VoiceMetrics
{
    double hnrMed = NAN;     ///< median per-frame HNR (dB) from the normalised autocorrelation at the period
    double envModDb = NAN;   ///< RMS of the 4 ms log-envelope minus its 60 ms moving average (dB), voiced
    double levelDb = NAN;    ///< voiced-region energy (dB re input)
    double glitchRate = NAN; ///< 10 ms frames per second where |E_out - E_in| > 6 dB (active audio)
    double glitchNearJoin = NAN; ///< fraction of those within 25 ms of a shiftable/rigid join
    double hnrHfMed = NAN;   ///< HNR of the 2-6 kHz band (aspiration/noise made periodic -> higher)
    double lagMs = NAN;      ///< envelope cross-correlation lag out vs in (alignment check)
    double jitter = NAN;     ///< median local period jitter of re-analysed marks (|dP| / P)
    double repeatFrac = NAN; ///< consecutive re-analysed periods with NCC > 0.99
    double repeatGridFrac = NAN; ///< same on a tracker-f0 grid (independent of the pitch-mark picker)
    double ltasStd = NAN;    ///< voiced long-term spectrum out/in, 1/3-octave 200 Hz-8 kHz: std of the dB deviation
    double ltasMaxDip = NAN; ///< most negative band deviation (dB, mean removed)
    std::string ltasBands;   ///< per-band deviations
    double crestHf = NAN;    ///< median crest (peak/RMS) of the 1-5 kHz band per voiced 20 ms frame (pulse sharpness)
};

/// Two cascaded RBJ band-passes (zero state), centre/Q set for roughly lo..hi Hz.
std::vector<float> bandpass(const std::vector<float>& x, double sr, double lo, double hi, bool zeroPhase = false)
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
        if (zeroPhase) std::reverse(y.begin(), y.end());
    }
    return y;
}

std::vector<double> hnrFrames(const std::vector<float>& y, const Analysis& A, double sr, double ratio)
{
    std::vector<double> out;
    const int64_t hop = int64_t(0.010 * sr), win = int64_t(0.030 * sr);
    for (int64_t c = win; c + win < int64_t(y.size()); c += hop)
    {
        if (classAt(A.segs, c) != SegmentClass::Voiced || edgeDist(A.segs, c) < int64_t(0.020 * sr)) continue;
        const double hz = A.track.hzAt(c);
        if (hz <= 0) continue;
        const double P = sr / (hz * ratio);
        const int64_t lo = int64_t(0.85 * P), hi = int64_t(std::ceil(1.15 * P));
        double best = 0;
        for (int64_t L = lo; L <= hi; ++L)
        {
            double xy = 0, xx = 0, yy = 0;
            for (int64_t t = c - win / 2; t < c + win / 2; ++t)
            {
                if (t + L >= int64_t(y.size())) break;
                xy += double(y[size_t(t)]) * y[size_t(t + L)];
                xx += double(y[size_t(t)]) * y[size_t(t)];
                yy += double(y[size_t(t + L)]) * y[size_t(t + L)];
            }
            if (xx > 0 && yy > 0) best = std::max(best, xy / std::sqrt(xx * yy));
        }
        best = std::clamp(best, 1e-3, 0.999);
        out.push_back(10 * std::log10(best / (1 - best)));
    }
    return out;
}

std::vector<double> logEnv(const std::vector<float>& y, double sr, int64_t& hop)
{
    hop = std::max<int64_t>(1, int64_t(0.001 * sr));
    const int64_t w = int64_t(0.004 * sr);
    std::vector<double> e;
    for (int64_t c = 0; c < int64_t(y.size()); c += hop)
    {
        double s = 0;
        int64_t cnt = 0;
        for (int64_t t = std::max<int64_t>(0, c - w / 2); t < std::min<int64_t>(int64_t(y.size()), c + w / 2); ++t, ++cnt)
            s += double(y[size_t(t)]) * y[size_t(t)];
        e.push_back(10 * std::log10(s / double(std::max<int64_t>(1, cnt)) + 1e-12));
    }
    return e;
}

PitchMarks gridMarks(const Analysis& A, double sr);

VoiceMetrics voiceMetrics(const std::vector<float>& in, const std::vector<float>& y, const Analysis& A, double sr,
                          double ratio, const std::vector<int64_t>& joins)
{
    VoiceMetrics m;
    m.hnrMed = pct(hnrFrames(y, A, sr, ratio), 50);
    // envelope modulation
    int64_t hop;
    const auto e = logEnv(y, sr, hop);
    const int64_t ma = 30; // +/- 30 frames = 60 ms
    std::vector<double> dev;
    for (int64_t k = ma; k + ma < int64_t(e.size()); ++k)
    {
        const int64_t p = k * hop;
        if (classAt(A.segs, p) != SegmentClass::Voiced || edgeDist(A.segs, p) < int64_t(0.030 * sr)) continue;
        double s = 0;
        for (int64_t j = k - ma; j <= k + ma; ++j) s += e[size_t(j)];
        dev.push_back(e[size_t(k)] - s / double(2 * ma + 1));
    }
    double ss = 0;
    for (double d : dev) ss += d * d;
    m.envModDb = dev.empty() ? NAN : std::sqrt(ss / double(dev.size()));
    // voiced level
    double ei = 0, eo = 0;
    for (size_t i = 0; i < in.size() && i < y.size(); ++i)
        if (classAt(A.segs, int64_t(i)) == SegmentClass::Voiced) ei += double(in[i]) * in[i], eo += double(y[i]) * y[i];
    m.levelDb = 10 * std::log10((eo + 1e-20) / (ei + 1e-20));
    // level glitches (10 ms frames, 5 ms hop)
    const int64_t fw = int64_t(0.010 * sr), fh = int64_t(0.005 * sr);
    double peakDb = -200;
    std::vector<double> Ein, Eout;
    std::vector<int64_t> pos;
    for (int64_t c = 0; c + fw <= int64_t(in.size()) && c + fw <= int64_t(y.size()); c += fh)
    {
        double a = 0, b = 0;
        for (int64_t t = c; t < c + fw; ++t) a += double(in[size_t(t)]) * in[size_t(t)], b += double(y[size_t(t)]) * y[size_t(t)];
        Ein.push_back(10 * std::log10(a / double(fw) + 1e-12));
        Eout.push_back(10 * std::log10(b / double(fw) + 1e-12));
        pos.push_back(c + fw / 2);
        peakDb = std::max(peakDb, Ein.back());
    }
    size_t g = 0, gj = 0;
    for (size_t k = 0; k < Ein.size(); ++k)
    {
        if (Ein[k] < peakDb - 45) continue;
        if (std::fabs(Eout[k] - Ein[k]) <= 6) continue;
        ++g;
        auto it = std::lower_bound(joins.begin(), joins.end(), pos[k]);
        int64_t d = INT64_MAX;
        if (it != joins.end()) d = std::min(d, *it - pos[k]);
        if (it != joins.begin()) d = std::min(d, pos[k] - *(it - 1));
        if (d < int64_t(0.025 * sr)) ++gj;
    }
    m.glitchRate = double(g) / (double(in.size()) / sr);
    m.glitchNearJoin = g ? double(gj) / double(g) : 0.0;
    {
        std::vector<double> dev;
        for (double fc = 200; fc <= 8000 && fc < 0.45 * sr; fc *= std::pow(2.0, 1.0 / 3))
        {
            const auto bi = bandpass(in, sr, fc / std::pow(2.0, 1.0 / 6), fc * std::pow(2.0, 1.0 / 6));
            const auto bo = bandpass(y, sr, fc / std::pow(2.0, 1.0 / 6), fc * std::pow(2.0, 1.0 / 6));
            double ei = 0, eo = 0;
            for (size_t i = 0; i < bi.size() && i < bo.size(); ++i)
                if (classAt(A.segs, int64_t(i)) == SegmentClass::Voiced) ei += double(bi[i]) * bi[i], eo += double(bo[i]) * bo[i];
            dev.push_back(10 * std::log10((eo + 1e-20) / (ei + 1e-20)));
        }
        double mean = 0;
        for (double d : dev) mean += d;
        mean /= double(dev.size());
        double ss = 0, mn = 1e9;
        char buf[16];
        for (double& d : dev)
        {
            d -= mean;
            ss += d * d;
            mn = std::min(mn, d);
            std::snprintf(buf, sizeof buf, "%+.1f ", d);
            m.ltasBands += buf;
        }
        m.ltasStd = std::sqrt(ss / double(dev.size()));
        m.ltasMaxDip = mn;
    }
    m.hnrHfMed = pct(hnrFrames(bandpass(y, sr, 2000, 6000), A, sr, ratio), 50);
    {
        const auto b = bandpass(y, sr, 1000, 5000);
        const int64_t w = int64_t(0.020 * sr);
        std::vector<double> cr;
        for (int64_t c = 0; c + w < int64_t(b.size()); c += w)
        {
            if (classAt(A.segs, c + w / 2) != SegmentClass::Voiced || edgeDist(A.segs, c + w / 2) < w) continue;
            double pk = 0, ss = 0;
            for (int64_t t = c; t < c + w; ++t) pk = std::max(pk, double(std::fabs(b[size_t(t)]))), ss += double(b[size_t(t)]) * b[size_t(t)];
            if (ss > 0) cr.push_back(pk / std::sqrt(ss / double(w)));
        }
        m.crestHf = pct(cr, 50);
    }
    {
        int64_t h1;
        const auto e1 = logEnv(in, sr, h1);
        const auto e2 = logEnv(y, sr, h1);
        double best = -1e300;
        int bl = 0;
        for (int L = -60; L <= 60; ++L)
        {
            double acc = 0;
            for (int64_t k = 60; k + 60 < int64_t(std::min(e1.size(), e2.size())); ++k)
                acc += std::max(e1[size_t(k)], -80.0) * std::max(e2[size_t(k + L)], -80.0);
            if (acc > best) best = acc, bl = L;
        }
        m.lagMs = double(bl) * double(h1) / sr * 1000.0;
    }
    {
        // Re-analyse the output (same pipeline) and measure its period-to-period behaviour.
        PitchTrack tr = trackPitch(y.data(), y.size(), sr);
        auto sg = classifySegments(y.data(), y.size(), sr, tr);
        auto mk = findPitchMarks(y.data(), y.size(), sr, tr, sg);
        std::vector<double> jit;
        for (size_t i = 0; i + 2 < mk.marks.size(); ++i)
        {
            if (classAt(sg, mk.marks[i]) != SegmentClass::Voiced || classAt(sg, mk.marks[i + 2]) != SegmentClass::Voiced) continue;
            const double p1 = double(mk.marks[i + 1] - mk.marks[i]), p2 = double(mk.marks[i + 2] - mk.marks[i + 1]);
            if (p2 > 1.3 * p1 || p1 > 1.3 * p2) continue;
            jit.push_back(std::fabs(p2 - p1) / (0.5 * (p1 + p2)));
        }
        m.jitter = pct(jit, 50);
        const auto c = markConsistency(y, mk.marks, sg, int64_t(sr / 60));
        size_t rep = 0;
        for (double v : c.nccBest) rep += v > 0.99;
        m.repeatFrac = c.nccBest.empty() ? NAN : double(rep) / double(c.nccBest.size());
        // Picker-independent variant: the re-analysed output's tracker-f0 grid (anchored at each run
        // start), so changing the mark picker does not move the yardstick.
        Analysis B;
        B.track = tr;
        B.segs = sg;
        const auto g = gridMarks(B, sr);
        const auto cg = markConsistency(y, g.marks, sg, int64_t(sr / 60));
        size_t repG = 0;
        for (double v : cg.nccBest) repG += v > 0.99;
        m.repeatGridFrac = cg.nccBest.empty() ? NAN : double(repG) / double(cg.nccBest.size());
    }
    return m;
}

// ---- isolation variants ----
std::vector<Segment> allVoicedSegments(const std::vector<Segment>& segs, double sr)
{
    // Rigid (Unvoiced/Breath) segments shorter than 200 ms with shiftable segments on both sides are
    // relabelled Voiced: one PSOLA region per phrase, no internal rigid joins.
    std::vector<Segment> out = segs;
    for (size_t i = 1; i + 1 < out.size(); ++i)
    {
        auto& s = out[i];
        if ((s.cls == SegmentClass::Unvoiced || s.cls == SegmentClass::Breath) && double(s.end - s.start) < 0.200 * sr &&
            shiftable(out[i - 1].cls) && shiftable(segs[i + 1].cls))
            s.cls = SegmentClass::Voiced;
    }
    return out;
}

PitchMarks gridMarks(const Analysis& A, double sr)
{
    // Voiced segments: a phase-continuous f0-synchronous grid (tracker f0) anchored on the run's first
    // production mark; Creak keeps its production marks.
    std::vector<int64_t> m;
    const auto& segs = A.segs;
    for (size_t s = 0; s < segs.size();)
    {
        if (!shiftable(segs[s].cls)) { ++s; continue; }
        size_t e = s + 1;
        while (e < segs.size() && shiftable(segs[e].cls)) ++e;
        const int64_t lo = segs[s].start, hi = segs[e - 1].end;
        auto it = std::lower_bound(A.marks.marks.begin(), A.marks.marks.end(), lo);
        double anchor = (it != A.marks.marks.end() && *it < hi) ? double(*it) : double(lo);
        std::vector<int64_t> run;
        const auto per = [&](double p) {
            const double hz = nearestVoicedHz(A.track, int64_t(p), 0.2);
            return hz > 0 ? sr / hz : 0.0;
        };
        for (double p = anchor; p < double(hi);)
        {
            if (classAt(segs, int64_t(p)) == SegmentClass::Voiced) run.push_back(int64_t(std::llround(p)));
            const double P = per(p);
            if (P <= 0) break;
            p += P;
        }
        std::vector<int64_t> back;
        for (double p = anchor;;)
        {
            const double P = per(p);
            if (P <= 0) break;
            p -= P;
            if (p < double(lo)) break;
            if (classAt(segs, int64_t(p)) == SegmentClass::Voiced) back.push_back(int64_t(std::llround(p)));
        }
        run.insert(run.begin(), back.rbegin(), back.rend());
        for (; it != A.marks.marks.end() && *it < hi; ++it)
            if (classAt(segs, *it) == SegmentClass::Creak) run.push_back(*it);
        std::sort(run.begin(), run.end());
        for (int64_t v : run)
            if (m.empty() || v - m.back() >= 8) m.push_back(v);
        s = e;
    }
    PitchMarks pm;
    pm.marks = m;
    return pm;
}

/// HF-energy pulse proxy: 1-5 kHz band energy, smoothed +/- 0.5 ms. Peaks at glottal closures in modal voice.
std::vector<double> pulseEnv(const std::vector<float>& x, double sr)
{
    const auto b = bandpass(x, sr, 1000, 5000, true); // forward + backward: no group delay
    const int64_t h = std::max<int64_t>(1, int64_t(0.0005 * sr));
    std::vector<double> e(b.size(), 0.0), c(b.size() + 1, 0.0);
    for (size_t i = 0; i < b.size(); ++i) c[i + 1] = c[i] + double(b[i]) * b[i];
    for (int64_t i = 0; i < int64_t(b.size()); ++i)
    {
        const int64_t lo = std::max<int64_t>(0, i - h), hi = std::min<int64_t>(int64_t(b.size()), i + h + 1);
        e[size_t(i)] = (c[size_t(hi)] - c[size_t(lo)]) / double(hi - lo);
    }
    return e;
}

/// Signed offset (fraction of the local interval) from each mark to the strongest HF pulse within
/// +/- half an interval; NAN where the pulse is not clear (peak < 2x the period's mean).
std::vector<double> pulseOffsets(const std::vector<double>& env, const std::vector<int64_t>& m)
{
    std::vector<double> off(m.size(), NAN);
    for (size_t i = 0; i < m.size(); ++i)
    {
        const int64_t P = i + 1 < m.size() ? m[i + 1] - m[i] : (i ? m[i] - m[i - 1] : 0);
        if (P < 8 || P > 2000) continue;
        const int64_t lo = m[i] - P / 2, hi = m[i] + P / 2;
        if (lo < 0 || hi >= int64_t(env.size())) continue;
        double best = -1, mean = 0;
        int64_t bp = m[i];
        for (int64_t t = lo; t < hi; ++t)
        {
            mean += env[size_t(t)];
            if (env[size_t(t)] > best) best = env[size_t(t)], bp = t;
        }
        mean /= double(hi - lo);
        if (best < 2 * mean) continue;
        off[i] = double(bp - m[i]) / double(P);
    }
    return off;
}

/// Fallback-mode runs: every mark moved by the run's median pulse offset (keeps the constant phase,
/// but centres the grains on the glottal pulse). Glottal runs unchanged.
PitchMarks pulseCentredMarks(const Analysis& A, const std::vector<double>& off)
{
    std::vector<int64_t> m = A.marks.marks;
    for (const auto& r : A.runs)
    {
        if (r.glottal || !r.hasVoiced) continue;
        std::vector<double> v;
        for (size_t i = 0; i < m.size(); ++i)
            if (A.marks.marks[i] >= r.lo && A.marks.marks[i] < r.hi && !std::isnan(off[i])) v.push_back(off[i]);
        if (v.size() < 5) continue;
        const double f = pct(v, 50);
        for (size_t i = 0; i < m.size(); ++i)
        {
            const int64_t a = A.marks.marks[i];
            if (a < r.lo || a >= r.hi) continue;
            const int64_t P = i + 1 < m.size() ? A.marks.marks[i + 1] - a : a - A.marks.marks[i - 1];
            m[i] = a + int64_t(std::llround(f * double(P)));
        }
    }
    std::sort(m.begin(), m.end());
    PitchMarks pm;
    for (int64_t v : m)
        if (pm.marks.empty() || v - pm.marks.back() >= 8) pm.marks.push_back(v);
    return pm;
}

AudioBuffer signalsmithShift(const AudioBuffer& in, double cents)
{
    signalsmith::stretch::SignalsmithStretch<float> st(12345);
    st.presetDefault(in.channels, float(in.sampleRate));
    st.setTransposeSemitones(float(cents / 100.0));
    st.setFormantFactor(1.0f, true); // keep formants (PSOLA's behaviour)
    const int n = int(in.frames());
    const int lat = st.inputLatency() + st.outputLatency();
    std::vector<std::vector<float>> ib(size_t(in.channels), std::vector<float>(size_t(n + lat), 0.f)),
        ob(size_t(in.channels), std::vector<float>(size_t(n + lat), 0.f));
    for (int c = 0; c < in.channels; ++c) std::copy(in.data[size_t(c)].begin(), in.data[size_t(c)].end(), ib[size_t(c)].begin());
    std::vector<float*> ip, op;
    for (int c = 0; c < in.channels; ++c) ip.push_back(ib[size_t(c)].data()), op.push_back(ob[size_t(c)].data());
    st.process(ip.data(), n + lat, op.data(), n + lat);
    AudioBuffer out;
    out.sampleRate = in.sampleRate;
    out.channels = in.channels;
    out.data.resize(size_t(in.channels));
    for (int c = 0; c < in.channels; ++c) out.data[size_t(c)].assign(ob[size_t(c)].begin() + lat, ob[size_t(c)].begin() + lat + n);
    return out;
}

struct Variant
{
    std::string tag, what;
    bool allVoiced = false, grid = false, noLevel = false;
    double ws = 0.0; ///< grain half-length scale; 0 = production (2.5-period grains)
    bool signalsmith = false;
    bool pulseCentred = false;
    bool forceGlottal = false;
};
} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> ids = {"p02", "p04", "p05", "p01"};
    double seconds = 20.0, offset = 0.0, cents = 200.0;
    std::string outName = "diag";
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a.rfind("--ids=", 0) == 0)
        {
            ids.clear();
            std::string v = a.substr(6), tok;
            for (size_t p = 0; p <= v.size(); ++p)
                if (p == v.size() || v[p] == ',') { if (!tok.empty()) ids.push_back(tok); tok.clear(); }
                else tok += v[p];
        }
        else if (a.rfind("--seconds=", 0) == 0) seconds = std::stod(a.substr(10));
        else if (a.rfind("--offset=", 0) == 0) offset = std::stod(a.substr(9));
        else if (a.rfind("--cents=", 0) == 0) cents = std::stod(a.substr(8));
        else if (a.rfind("--out=", 0) == 0) outName = a.substr(6);
        else { std::fprintf(stderr, "usage: hvda_diagnose [--ids=p02,p04] [--seconds=20] [--offset=0] [--cents=200] [--out=diag]\n"); return 2; }
    }
    // Output folder name under the git-ignored tools/spike/out/ (never anywhere else).
    if (outName.empty() || outName.find('/') != std::string::npos || outName.find("..") != std::string::npos)
    {
        std::fprintf(stderr, "--out takes a plain folder name under tools/spike/out/\n");
        return 2;
    }
    const fs::path inDir = "tools/spike/out/preview", outDir = fs::path("tools/spike/out") / outName;
    fs::create_directories(outDir);
    const double ratio = std::exp2(cents / 1200.0);
    char cl[16];
    std::snprintf(cl, sizeof cl, "%+gc", cents);

    const std::vector<Variant> variants = {
        {"iso1_baseline", "current engine"},
        {"iso2_nolevel", "level-match gain disabled", false, false, true},
        {"iso3_allvoiced", "rigid Unvoiced/Breath < 200 ms inside voiced runs relabelled Voiced (no internal joins)", true},
        {"iso4_gridmarks", "marks = tracker-f0 grid (no glottal picking)", false, true},
        {"iso5_3period", "grain windows 3 periods (half-lengths x1.5)", false, false, false, 1.5},
        {"iso6_signalsmith", "Signalsmith stretch, formants kept", false, false, false, 0.0, true},
        {"iso7_combo", "2+3+4+5 together (best-case PSOLA here)", true, true, true, 1.5},
        {"iso8_pulsecentred", "fallback-mode marks moved by the run's median offset to the HF pulse (grain centred near glottal closure)", false, false, false, 0.0, false, true},
        {"iso9_forceglottal", "residual (glottal) marks in every run, no constant-phase fallback", false, false, false, 0.0, false, false, true},
        {"iso10_2period", "two-period grains (production before task 6.6)", false, false, false, 1.0},
    };

    std::string tagIds;
    for (const auto& id : ids) tagIds += (tagIds.empty() ? "" : "_") + id;
    std::FILE* md = std::fopen((outDir / ("summary_" + tagIds + ".md")).string().c_str(), "w");
    for (const auto& id : ids)
    {
        const fs::path src = inDir / (id + "__orig.wav");
        if (!fs::exists(src)) { std::printf("%s: missing %s\n", id.c_str(), src.string().c_str()); continue; }
        AudioBuffer full = readWav(src.string());
        const double sr = full.sampleRate;
        const size_t a0 = std::min(full.frames(), size_t(offset * sr));
        const size_t len = std::min(full.frames() - a0, size_t(seconds * sr));
        AudioBuffer in;
        in.sampleRate = sr;
        in.channels = full.channels;
        in.data.resize(full.data.size());
        for (size_t c = 0; c < full.data.size(); ++c) in.data[c].assign(full.data[c].begin() + long(a0), full.data[c].begin() + long(a0 + len));
        const auto mono = midOf(in);
        writeWav((outDir / (id + "__orig.wav")).string(), in, 24);

        Analysis A;
        A.track = trackPitch(mono.data(), len, sr);
        A.segs = classifySegments(mono.data(), len, sr, A.track);
        A.marks = findPitchMarks(mono.data(), len, sr, A.track, A.segs, &A.runs);
        const double dur = double(len) / sr;

        std::fprintf(md, "\n## %s (%.1f s, %.0f Hz, %d ch)\n\n", id.c_str(), dur, sr, in.channels);

        // ---- segmentation ----
        double clsDur[5] = {0, 0, 0, 0, 0};
        int clsCnt[5] = {0, 0, 0, 0, 0};
        int short30 = 0;
        for (const auto& s : A.segs)
        {
            clsDur[int(s.cls)] += double(s.end - s.start) / sr;
            clsCnt[int(s.cls)]++;
            short30 += double(s.end - s.start) < 0.030 * sr;
        }
        std::fprintf(md, "### Segmentation\n\n| class | count | seconds | %% |\n|---|---|---|---|\n");
        for (int c = 0; c < 5; ++c)
            std::fprintf(md, "| %s | %d | %.2f | %.1f |\n", className(SegmentClass(c)), clsCnt[c], clsDur[c], 100 * clsDur[c] / dur);
        std::fprintf(md, "\nsegments %zu (%.1f/s), < 30 ms: %d\n\n", A.segs.size(), double(A.segs.size()) / dur, short30);
        std::vector<int64_t> periodicFrames; // centres of periodic 10 ms frames inside rigid segments
        {
            // Periodic material left rigid (never shifted): 30 ms frames in Unvoiced/Breath whose
            // normalised autocorrelation at the tracker's candidate period (0.85-1.15x) exceeds 0.7.
            double perT[5] = {0, 0, 0, 0, 0}, allT[5] = {0, 0, 0, 0, 0};
            const int64_t hop = int64_t(0.010 * sr), win = int64_t(0.030 * sr);
            for (int64_t c = win; c + 2 * win < int64_t(len); c += hop)
            {
                const auto cls = classAt(A.segs, c);
                allT[int(cls)] += 0.010;
                if (cls != SegmentClass::Unvoiced && cls != SegmentClass::Breath) continue;
                const size_t fi = size_t(std::clamp<int64_t>(c / A.track.hop, 0, int64_t(A.track.frames.size()) - 1));
                const double hz = A.track.frames[fi].hz;
                if (hz <= 0) continue;
                const double P = sr / hz;
                double best = 0;
                for (int64_t L = int64_t(0.85 * P); L <= int64_t(1.15 * P) + 1; ++L)
                {
                    double xy = 0, xx = 0, yy = 0;
                    for (int64_t t = c - win / 2; t < c + win / 2 && t + L < int64_t(len); ++t)
                        xy += double(mono[size_t(t)]) * mono[size_t(t + L)], xx += double(mono[size_t(t)]) * mono[size_t(t)],
                            yy += double(mono[size_t(t + L)]) * mono[size_t(t + L)];
                    if (xx > 0 && yy > 0) best = std::max(best, xy / std::sqrt(xx * yy));
                }
                if (best > 0.7) perT[int(cls)] += 0.010, periodicFrames.push_back(c);
            }
            std::fprintf(md, "Periodic (NCC > 0.7 at tracker candidate) time left rigid: Unvoiced %.2f s of %.2f s (%.0f%%), Breath %.2f s of %.2f s (%.0f%%)\n\n",
                         perT[2], allT[2], 100 * perT[2] / std::max(1e-9, allT[2]), perT[1], allT[1], 100 * perT[1] / std::max(1e-9, allT[1]));
            // Per rigid segment touching a shiftable one: periodic share. Those > 50% stay at the original pitch
            // right next to shifted voice (an audible pitch flip at the word edge).
            int nFlip = 0;
            double flipDur = 0;
            std::string rows;
            for (size_t i = 0; i < A.segs.size(); ++i)
            {
                const auto& sg = A.segs[i];
                if (sg.cls != SegmentClass::Unvoiced && sg.cls != SegmentClass::Breath) continue;
                const bool touches = (i > 0 && shiftable(A.segs[i - 1].cls)) || (i + 1 < A.segs.size() && shiftable(A.segs[i + 1].cls));
                const auto lo = std::lower_bound(periodicFrames.begin(), periodicFrames.end(), sg.start);
                const auto hi = std::lower_bound(periodicFrames.begin(), periodicFrames.end(), sg.end);
                const double perDur = 0.010 * double(hi - lo), segDur = double(sg.end - sg.start) / sr;
                if (!touches || perDur < 0.5 * segDur || perDur < 0.02) continue;
                ++nFlip;
                flipDur += segDur;
                char buf[160];
                std::snprintf(buf, sizeof buf, "%7.3f %6.0f ms %-8s periodic %3.0f%%\n", double(sg.start) / sr, 1000 * segDur, className(sg.cls), 100 * perDur / segDur);
                rows += buf;
            }
            std::fprintf(md, "Rigid segments next to shiftable ones that are mostly periodic (left at original pitch): %d, %.2f s\n\n```\n%s```\n\n", nFlip, flipDur, rows.c_str());
        }

        // breath context: what sits between voiced phrases
        {
            int brNextVoiced = 0, shortIslands = 0, quietIslands = 0;
            double voicedE = 0, voicedN = 0;
            for (const auto& s : A.segs)
                if (s.cls == SegmentClass::Voiced)
                    for (int64_t t = s.start; t < s.end; ++t) voicedE += double(mono[size_t(t)]) * mono[size_t(t)], voicedN += 1;
            const double vDb = 10 * std::log10(voicedE / std::max(1.0, voicedN) + 1e-20);
            std::fprintf(md, "Breath segments (s, len ms, prev | next, level dB re mean voiced):\n\n```\n");
            for (size_t i = 0; i < A.segs.size(); ++i)
            {
                const auto& s = A.segs[i];
                double e = 0;
                for (int64_t t = s.start; t < s.end; ++t) e += double(mono[size_t(t)]) * mono[size_t(t)];
                const double db = 10 * std::log10(e / double(std::max<int64_t>(1, s.end - s.start)) + 1e-20) - vDb;
                const auto prev = i ? A.segs[i - 1].cls : SegmentClass::Silence;
                const auto next = i + 1 < A.segs.size() ? A.segs[i + 1].cls : SegmentClass::Silence;
                if (s.cls == SegmentClass::Breath)
                {
                    brNextVoiced += shiftable(prev) || shiftable(next);
                    std::fprintf(md, "%7.3f %6.0f  %-8s| %-8s %6.1f\n", double(s.start) / sr, 1000.0 * double(s.end - s.start) / sr,
                                 className(prev), className(next), db);
                }
                // short shiftable islands bounded by non-shiftable material: candidate mis-voiced breath/noise
                if (shiftable(s.cls) && (i == 0 || !shiftable(prev)) && (i + 1 >= A.segs.size() || !shiftable(next)) &&
                    double(s.end - s.start) < 0.100 * sr)
                {
                    ++shortIslands;
                    quietIslands += db < -15;
                }
            }
            std::fprintf(md, "```\n\nBreath segments touching a shiftable segment: %d; isolated shiftable islands < 100 ms: %d (of which < -15 dB re voiced: %d)\n\n",
                         brNextVoiced, shortIslands, quietIslands);
        }

        // ---- marks ----
        std::vector<double> relDev;
        for (size_t i = 0; i + 1 < A.marks.marks.size(); ++i)
        {
            const int64_t m0 = A.marks.marks[i], m1 = A.marks.marks[i + 1];
            if (classAt(A.segs, m0) != SegmentClass::Voiced || classAt(A.segs, m1) != SegmentClass::Voiced) continue;
            const double hz = A.track.hzAt((m0 + m1) / 2);
            if (hz <= 0) continue;
            relDev.push_back(double(m1 - m0) / (sr / hz) - 1.0);
        }
        double glotDur = 0, fbDur = 0;
        int glotRuns = 0, fbRuns = 0;
        for (const auto& r : A.runs)
            if (r.hasVoiced) (r.glottal ? (glotDur += double(r.hi - r.lo) / sr, ++glotRuns) : (fbDur += double(r.hi - r.lo) / sr, ++fbRuns));
        const auto cons = markConsistency(mono, A.marks.marks, A.segs, int64_t(sr / 60));
        const auto gm = gridMarks(A, sr);
        const auto consG = markConsistency(mono, gm.marks, A.segs, int64_t(sr / 60));
        const auto pEnv = pulseEnv(mono, sr);
        const auto pOff = pulseOffsets(pEnv, A.marks.marks);
        std::vector<double> offGl, offFb;
        for (size_t i = 0; i < A.marks.marks.size(); ++i)
        {
            if (std::isnan(pOff[i]) || classAt(A.segs, A.marks.marks[i]) != SegmentClass::Voiced) continue;
            for (const auto& r : A.runs)
                if (A.marks.marks[i] >= r.lo && A.marks.marks[i] < r.hi) (r.glottal ? offGl : offFb).push_back(std::fabs(pOff[i]));
        }

        // ---- engine renders ----
        const auto render = [&](const std::vector<Segment>& segs, const PitchMarks& marks, double c, GrainEngineDebugOptions o) {
            GrainEngine eng(sr);
            eng.setDebugOptions(o);
            PitchMap pm;
            pm.cents = {{0, float(c)}};
            TimeMap tm;
            AudioBuffer out;
            eng.process(in, marks, segs, pm, tm, out, 0, eng.outputLength(in, segs, pm, tm));
            return out;
        };
        // ratio-1 null (+0.0001 c), with and without level match
        double nullDb[2];
        for (int k = 0; k < 2; ++k)
        {
            GrainEngineDebugOptions o;
            o.disableLevelMatch = k == 1;
            const auto out = midOf(render(A.segs, A.marks, 0.0001, o));
            double e = 0, r = 0;
            for (size_t i = 0; i < len; ++i)
                if (classAt(A.segs, int64_t(i)) == SegmentClass::Voiced)
                    e += double(mono[i]) * mono[i], r += (double(out[i]) - mono[i]) * (double(out[i]) - mono[i]);
            nullDb[k] = 10 * std::log10((r + 1e-30) / (e + 1e-30));
        }

        GrainEngineDebugStats st;
        GrainEngineDebugOptions o0;
        o0.stats = &st;
        const AudioBuffer base = render(A.segs, A.marks, cents, o0);
        GrainEngineDebugStats stDown;
        GrainEngineDebugOptions oD;
        oD.stats = &stDown;
        (void)render(A.segs, A.marks, -cents, oD);

        std::fprintf(md, "### Pitch marks\n\n");
        std::fprintf(md, "| metric | value |\n|---|---|\n");
        std::fprintf(md, "| marks | %zu |\n| voiced intervals measured | %zu |\n", A.marks.marks.size(), relDev.size());
        std::fprintf(md, "| interval/period outside ±15%% | %.1f%% |\n| outside ±30%% | %.1f%% |\n", 100 * fracAbove(relDev, 0.15), 100 * fracAbove(relDev, 0.30));
        std::fprintf(md, "| runs glottal / fallback | %d / %d (%.2f s / %.2f s, fallback %.0f%% of voiced-run time) |\n", glotRuns, fbRuns, glotDur, fbDur,
                     100 * fbDur / std::max(1e-9, glotDur + fbDur));
        int gapMarks = 0, noPitch = 0, shiftRegions = 0, edgeMarks = 0, shortShift = 0;
        for (const auto& r : st.regions)
            if (r.shift)
            {
                ++shiftRegions;
                gapMarks += r.gapMarks;
                edgeMarks += r.edgeMarks;
                noPitch += r.noPitch;
                shortShift += double(r.b - r.a) < 0.060 * sr;
            }
        std::fprintf(md, "| virtual gap marks (engine, +%g c) | %d (%.1f%% of marks) |\n", cents, gapMarks, 100.0 * gapMarks / std::max<size_t>(1, A.marks.marks.size()));
        std::fprintf(md, "| virtual edge marks | %d |\n", edgeMarks);
        std::fprintf(md, "| production marks: |offset|/period median, p90; >10%% | %.3f, %.3f; %.1f%% |\n", pct([&] { auto v = cons.offFrac; for (auto& x : v) x = std::fabs(x); return v; }(), 50),
                     pct([&] { auto v = cons.offFrac; for (auto& x : v) x = std::fabs(x); return v; }(), 90), 100 * fracAbove(cons.offFrac, 0.10));
        std::fprintf(md, "| production marks: NCC consecutive periods at mark / best (median) | %.3f / %.3f (n=%zu) |\n", pct(cons.nccAtMark, 50), pct(cons.nccBest, 50), cons.nccAtMark.size());
        std::fprintf(md, "| grid marks: |offset|/period median, p90; >10%% | %.3f, %.3f; %.1f%% |\n", pct([&] { auto v = consG.offFrac; for (auto& x : v) x = std::fabs(x); return v; }(), 50),
                     pct([&] { auto v = consG.offFrac; for (auto& x : v) x = std::fabs(x); return v; }(), 90), 100 * fracAbove(consG.offFrac, 0.10));
        std::fprintf(md, "| grid marks: NCC at mark / best (median) | %.3f / %.3f (n=%zu) |\n", pct(consG.nccAtMark, 50), pct(consG.nccBest, 50), consG.nccAtMark.size());
        std::fprintf(md, "| HF pulse distance from mark, glottal runs: median, p75 (|frac of period|, n) | %.3f, %.3f (n=%zu) |\n", pct(offGl, 50), pct(offGl, 75), offGl.size());
        std::fprintf(md, "| HF pulse distance from mark, fallback runs: median, p75 | %.3f, %.3f (n=%zu) |\n\n", pct(offFb, 50), pct(offFb, 75), offFb.size());

        std::fprintf(md, "### Ratio-1 resynthesis null (+0.0001 c, voiced samples)\n\nlevel match on: %.1f dB; off: %.1f dB\n\n", nullDb[0], nullDb[1]);

        // ---- level-match gains ----
        for (int dir = 0; dir < 2; ++dir)
        {
            const auto& S = dir ? stDown : st;
            std::vector<double> gdb, rawdb, dd;
            size_t clamp = 0, cnt = 0;
            for (size_t k = 0; k < S.gains.size(); ++k)
            {
                const auto& g = S.gains[k];
                if (g.unity) continue;
                ++cnt;
                clamp += g.clamped;
                gdb.push_back(20 * std::log10(g.smoothed));
                rawdb.push_back(20 * std::log10(g.raw));
                if (k > 0 && !S.gains[k - 1].unity && g.t - S.gains[k - 1].t < 0.03 * sr)
                    dd.push_back(20 * std::log10(g.smoothed / S.gains[k - 1].smoothed));
            }
            std::fprintf(md, "### Level-match gain (%+g c)\n\n| stat | applied (smoothed) dB | raw dB |\n|---|---|---|\n", dir ? -cents : cents);
            for (double p : {1.0, 10.0, 50.0, 90.0, 99.0})
                std::fprintf(md, "| p%g | %+.2f | %+.2f |\n", p, pct(gdb, p), pct(rawdb, p));
            std::fprintf(md, "\nmarks %zu; raw clamped (±12 dB) %.2f%%; |Δ applied| between consecutive marks: median %.2f dB, p99 %.2f dB\n\n", cnt,
                         100.0 * double(clamp) / double(std::max<size_t>(1, cnt)), pct([&] { auto v = dd; for (auto& x : v) x = std::fabs(x); return v; }(), 50),
                         pct([&] { auto v = dd; for (auto& x : v) x = std::fabs(x); return v; }(), 99));
        }

        // ---- joins / stutter candidates ----
        std::vector<int64_t> joins;
        for (size_t k = 1; k < st.regions.size(); ++k)
            if (st.regions[k].shift != st.regions[k - 1].shift) joins.push_back(st.regions[k].B0);
        std::vector<double> gaps;
        for (size_t k = 1; k < joins.size(); ++k) gaps.push_back(1000.0 * double(joins[k] - joins[k - 1]) / sr);
        size_t within100 = 0;
        for (double g : gaps) within100 += g < 100;
        std::fprintf(md, "### Joins (shiftable <-> rigid, each = PSOLA continuation + 5 ms crossfade)\n\n");
        {
            std::vector<double> headP, tailP;
            for (const auto& r : st.regions)
            {
                if (!r.shift) continue;
                auto it = std::lower_bound(A.marks.marks.begin(), A.marks.marks.end(), r.a);
                auto jt = std::lower_bound(A.marks.marks.begin(), A.marks.marks.end(), r.b);
                if (it == jt || jt - it < 2) continue;
                const double P0 = double(*(it + 1) - *it), P1 = double(*(jt - 1) - *(jt - 2));
                headP.push_back(double(*it - r.a) / P0);
                tailP.push_back(double(r.b - *(jt - 1)) / P1);
            }
            size_t h2 = 0, t2 = 0;
            for (double v : headP) h2 += v > 2;
            for (double v : tailP) t2 += v > 2;
            std::fprintf(md, "Unmarked region edges (synthesised from constant-period extrapolated virtual marks): head median %.1f, p90 %.1f periods (> 2: %zu); tail median %.1f, p90 %.1f periods (> 2: %zu)\n\n",
                         pct(headP, 50), pct(headP, 90), h2, pct(tailP, 50), pct(tailP, 90), t2);
        }
        std::fprintf(md, "shiftable regions %d (< 60 ms: %d; < 2 marks -> unshifted 5 ms grid: %d); joins %zu (%.1f/s); time between joins median %.0f ms, p10 %.0f ms; < 100 ms apart: %zu\n\n",
                     shiftRegions, shortShift, noPitch, joins.size(), double(joins.size()) / dur, pct(gaps, 50), pct(gaps, 10), within100);
        {
            std::ofstream ev(outDir / (id + "__events.csv"));
            ev << "type,time_s,detail\n";
            for (const auto& r : st.regions)
            {
                char buf[200];
                if (r.shift)
                {
                    std::snprintf(buf, sizeof buf, "shift_region,%.4f,len_ms=%.1f real=%d gap=%d noPitch=%d\n", double(r.B0) / sr,
                                  1000.0 * double(r.b - r.a) / sr, r.realMarks, r.gapMarks, int(r.noPitch));
                    ev << buf;
                }
            }
            for (int64_t j : joins) ev << "join," << double(j) / sr << ",\n";
            for (double g : st.gapMarkPos) ev << "gap_mark," << g / sr << ",\n";
            for (const auto& g : st.gains)
                if (g.clamped) ev << "gain_clamp," << g.t / sr << ",raw_db=" << 20 * std::log10(g.raw) << "\n";
        }

        // ---- isolation renders + per-render metrics ----
        std::fprintf(md, "### Isolation renders (%s)\n\n| render | what it isolates | LTAS dev std / max dip dB | HF crest | HNR dB | HNR 2-6k dB | jitter | periods NCC>0.99 | periods NCC>0.99 (grid) | env-mod dB | voiced level dB | level glitches /s | near join | lag ms |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n", cl);
        const auto vmIn = voiceMetrics(mono, mono, A, sr, 1.0, joins);
        std::fprintf(md, "| orig | input | 0 | %.2f | %.2f | %.2f | %.4f | %.1f%% | %.1f%% | %.2f | 0 | - | - | 0 |\n", vmIn.crestHf, vmIn.hnrMed, vmIn.hnrHfMed, vmIn.jitter, 100 * vmIn.repeatFrac, 100 * vmIn.repeatGridFrac, vmIn.envModDb);
        const auto segsAV = allVoicedSegments(A.segs, sr);
        std::string ltasLines;
        for (const auto& v : variants)
        {
            AudioBuffer out;
            std::vector<int64_t> vj = joins;
            if (v.signalsmith)
                out = signalsmithShift(in, cents);
            else if (v.tag == "iso1_baseline")
                out = base;
            else
            {
                GrainEngineDebugOptions o;
                o.disableLevelMatch = v.noLevel;
                o.windowScale = v.ws;
                GrainEngineDebugStats vs;
                o.stats = &vs;
                Analysis B = A;
                if (v.allVoiced) B.segs = segsAV;
                PitchMarks mk = v.grid ? gridMarks(B, sr) : v.pulseCentred ? pulseCentredMarks(A, pOff) : A.marks;
                if (v.forceGlottal) mk = findPitchMarks(mono.data(), len, sr, A.track, A.segs, nullptr, true);
                out = render(B.segs, mk, cents, o);
                vj.clear();
                for (size_t k = 1; k < vs.regions.size(); ++k)
                    if (vs.regions[k].shift != vs.regions[k - 1].shift) vj.push_back(vs.regions[k].B0);
            }
            const auto om = midOf(out);
            const auto vm = voiceMetrics(mono, om, A, sr, ratio, vj);
            std::fprintf(md, "| %s | %s | %.2f / %.1f | %.2f | %.2f | %.2f | %.4f | %.1f%% | %.1f%% | %.2f | %+.2f | %.2f | %.0f%% (joins %zu) | %.0f |\n", v.tag.c_str(), v.what.c_str(), vm.ltasStd, vm.ltasMaxDip, vm.crestHf, vm.hnrMed,
                         vm.hnrHfMed, vm.jitter, 100 * vm.repeatFrac, 100 * vm.repeatGridFrac, vm.envModDb, vm.levelDb, vm.glitchRate, 100 * vm.glitchNearJoin, vj.size(), vm.lagMs);
            ltasLines += "- " + v.tag + ": " + vm.ltasBands + "\n";
            writeWav((outDir / (id + "__" + v.tag + "_" + cl + ".wav")).string(), out, 24);
            std::printf("%s %s done\n", id.c_str(), v.tag.c_str());
            std::fflush(stdout);
        }
        std::fprintf(md, "\nLTAS out/in per 1/3-octave band from 200 Hz (dB, mean removed):\n\n%s\n", ltasLines.c_str());
        std::fflush(md);
    }
    std::fclose(md);
    return 0;
}
