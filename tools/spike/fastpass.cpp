// Fast-delivery diagnostics (task 6.7, step 0): finds the fastest-delivery passages of each preview
// excerpt (shiftable-run onsets per second), reports per passage what the analysis and the engine do
// there, and renders isolation variants that switch one suspect mechanism at a time.
// Offline tool; allocation and I/O are fine. Reads tools/spike/out/preview/pNN__orig.wav; writes only
// under tools/spike/out/<out>/ (git-ignored).
#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace hvda;

namespace
{
constexpr double kPi = 3.14159265358979323846;

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }
bool rigid(SegmentClass c) { return !shiftable(c); }
const char* cn(SegmentClass c)
{
    switch (c)
    {
        case SegmentClass::Silence: return "Sil";
        case SegmentClass::Breath: return "Br";
        case SegmentClass::Unvoiced: return "Unv";
        case SegmentClass::Voiced: return "Voi";
        case SegmentClass::Creak: return "Crk";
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

std::vector<float> biquad(const std::vector<float>& x, double sr, double fc, bool high)
{
    const double w0 = 2 * kPi * std::min(fc, 0.4 * sr) / sr, al = std::sin(w0) / (2 * 0.7071067811865476), cw = std::cos(w0);
    const double a0 = 1 + al;
    double b0, b1, b2;
    if (high) b0 = (1 + cw) / 2 / a0, b1 = -(1 + cw) / a0, b2 = b0;
    else b0 = (1 - cw) / 2 / a0, b1 = (1 - cw) / a0, b2 = b0;
    const double a1 = -2 * cw / a0, a2 = (1 - al) / a0;
    std::vector<float> y(x.size());
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double v = x[i], o = b0 * v + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1, x1 = v, y2 = y1, y1 = o;
        y[i] = float(o);
    }
    return y;
}

SegmentClass classAt(const std::vector<Segment>& segs, int64_t p)
{
    auto it = std::upper_bound(segs.begin(), segs.end(), p, [](int64_t v, const Segment& s) { return v < s.start; });
    return it == segs.begin() ? SegmentClass::Silence : (it - 1)->cls;
}

double nearestHz(const PitchTrack& tr, int64_t p, double reachSec)
{
    if (tr.frames.empty()) return 0;
    const int64_t i0 = std::clamp<int64_t>((p - tr.frames.front().samplePos) / tr.hop, 0, int64_t(tr.frames.size()) - 1);
    const int64_t maxK = int64_t(reachSec * tr.sampleRate) / tr.hop + 1;
    for (int64_t k = 0; k <= maxK; ++k)
        for (int64_t s : {i0 - k, i0 + k})
            if (s >= 0 && s < int64_t(tr.frames.size()) && tr.frames[size_t(s)].voiced) return tr.frames[size_t(s)].hz;
    return 0;
}

/// Per-hop input features: level (10 ms), HF fraction (> 3 kHz), aligned periodicity at the nearest
/// tracked f0 (lowpassed 3 kHz, chunks of half a period each aligned within +/-4 %), tracker voicing.
struct Frames
{
    int hop = 0;
    std::vector<double> db, hf, per;
    std::vector<bool> trk;
};

Frames frameFeatures(const std::vector<float>& x, double sr, const PitchTrack& tr)
{
    Frames F;
    F.hop = tr.hop;
    const auto lp = biquad(x, sr, 3000, false), hp = biquad(x, sr, 3000, true);
    const int64_t n = int64_t(x.size()), hop = tr.hop, nf = n / hop;
    const int64_t w10 = int64_t(0.010 * sr);
    for (int64_t f = 0; f < nf; ++f)
    {
        const int64_t c = f * hop;
        double e = 0, h = 0;
        for (int64_t t = std::max<int64_t>(0, c - w10 / 2); t < std::min(n, c + w10 / 2); ++t)
            e += double(x[size_t(t)]) * x[size_t(t)], h += double(hp[size_t(t)]) * hp[size_t(t)];
        F.db.push_back(10 * std::log10(e / double(w10) + 1e-20));
        F.hf.push_back(e > 1e-20 ? h / e : 0);
        const size_t ti = size_t(std::clamp<int64_t>(f, 0, int64_t(tr.frames.size()) - 1));
        F.trk.push_back(tr.frames[ti].voiced);
        const double hz = nearestHz(tr, c, 0.150);
        double r = 0;
        if (hz > 0)
        {
            const double P = sr / hz;
            const int64_t win = int64_t(std::ceil(std::max(0.015 * sr, 2.5 * P)));
            const int64_t w0 = c - win / 2, w1 = c + win / 2;
            const int64_t lo = int64_t(std::floor(0.85 * P)), hi = int64_t(std::ceil(1.15 * P));
            if (w0 >= 0 && w1 + hi < n)
            {
                auto sums = [&](int64_t lag, int64_t i0, int64_t i1, double& xy, double& xx, double& yy) {
                    xy = xx = yy = 0;
                    for (int64_t i = i0; i < i1; ++i)
                    {
                        const double a = lp[size_t(i)], b = lp[size_t(i + lag)];
                        xy += a * b, xx += a * a, yy += b * b;
                    }
                };
                double xy, xx, yy, best = -2;
                int64_t bl = lo;
                for (int64_t L = lo; L <= hi; ++L)
                {
                    sums(L, w0, w1 - L, xy, xx, yy);
                    const double q = xx * yy > 0 ? xy / std::sqrt(xx * yy) : 0;
                    if (q > best) best = q, bl = L;
                }
                const int64_t usable = (w1 - bl) - w0;
                const int64_t chunks = std::max<int64_t>(1, std::lround(2.0 * (double(w1 - w0) / P - 1.0)));
                const int64_t jl = std::max<int64_t>(1, int64_t(0.04 * P));
                double pxy = 0, pxx = 0, pyy = 0;
                for (int64_t k = 0; k < chunks; ++k)
                {
                    const int64_t i0 = w0 + usable * k / chunks, i1 = w0 + usable * (k + 1) / chunks;
                    double bq = -2, bxy = 0, bxx = 0, byy = 0;
                    for (int64_t L = bl - jl; L <= bl + jl; ++L)
                    {
                        sums(L, i0, i1, xy, xx, yy);
                        const double q = xx * yy > 0 ? xy / std::sqrt(xx * yy) : 0;
                        if (q > bq) bq = q, bxy = xy, bxx = xx, byy = yy;
                    }
                    pxy += bxy, pxx += bxx, pyy += byy;
                }
                r = pxx * pyy > 0 ? std::max(0.0, pxy / std::sqrt(pxx * pyy)) : 0;
            }
        }
        F.per.push_back(r);
    }
    return F;
}

struct Analysis
{
    PitchTrack track;
    std::vector<Segment> segs;
    PitchMarks marks;
    std::vector<PitchMarkRunInfo> runs;
};

/// Shiftable runs (maximal adjacent Voiced/Creak segments) as [start, end).
std::vector<std::pair<int64_t, int64_t>> shiftRuns(const std::vector<Segment>& segs)
{
    std::vector<std::pair<int64_t, int64_t>> r;
    for (size_t i = 0; i < segs.size();)
    {
        if (!shiftable(segs[i].cls)) { ++i; continue; }
        size_t j = i;
        while (j < segs.size() && shiftable(segs[j].cls)) ++j;
        r.push_back({segs[i].start, segs[j - 1].end});
        i = j;
    }
    return r;
}

std::vector<Segment> coalesce(const std::vector<Segment>& in)
{
    std::vector<Segment> out;
    for (const auto& s : in)
        if (!out.empty() && out.back().cls == s.cls) out.back().end = s.end;
        else out.push_back(s);
    return out;
}

/// Isolation: frames of rigid segments that are periodic (aligned NCC >= thr) with low HF fraction,
/// in runs >= 15 ms, between shiftable runs no more than 300 ms apart (inside a phrase), relabelled Voiced.
std::vector<Segment> relabelPeriodic(const std::vector<Segment>& segs, const Frames& F, double sr, double thr)
{
    std::vector<Segment> out;
    const int64_t hop = F.hop, minRun = int64_t(0.015 * sr);
    for (size_t i = 0; i < segs.size(); ++i)
    {
        const auto& s = segs[i];
        const bool inPhrase = s.cls != SegmentClass::Silence && rigid(s.cls) &&
                              ((i > 0 && shiftable(segs[i - 1].cls)) || (i + 1 < segs.size() && shiftable(segs[i + 1].cls)));
        if (!inPhrase) { out.push_back(s); continue; }
        // periodic sub-runs at hop resolution
        int64_t pos = s.start;
        int64_t f = s.start / hop;
        while (f * hop < s.end)
        {
            const size_t fi = size_t(std::min<int64_t>(f, int64_t(F.per.size()) - 1));
            const bool p = F.per[fi] >= thr && F.hf[fi] < 0.25;
            int64_t g = f;
            while (g * hop < s.end)
            {
                const size_t gi = size_t(std::min<int64_t>(g, int64_t(F.per.size()) - 1));
                if ((F.per[gi] >= thr && F.hf[gi] < 0.25) != p) break;
                ++g;
            }
            const int64_t a = std::max(pos, f * hop), b = std::min(s.end, g * hop);
            if (b > a) out.push_back({a, b, (p && b - a >= minRun) ? SegmentClass::Voiced : s.cls, s.confidence});
            pos = b;
            f = g;
        }
        if (pos < s.end) out.push_back({pos, s.end, s.cls, s.confidence});
    }
    return coalesce(out);
}

/// Isolation: rigid gaps shorter than maxSec between two shiftable runs relabelled Voiced. noiseGuard:
/// only gaps that are not noise (median HF fraction < 0.25 or 12 dB below the quieter neighbour).
std::vector<Segment> mergeGaps(const std::vector<Segment>& segs, const Frames& F, double sr, double maxSec, bool noiseGuard)
{
    std::vector<Segment> out = segs;
    // group rigid stretches between shiftable segments
    for (size_t i = 1; i + 1 < out.size(); ++i)
    {
        if (!rigid(out[i].cls) || !shiftable(out[i - 1].cls)) continue;
        size_t j = i;
        while (j < out.size() && rigid(out[j].cls)) ++j;
        if (j >= out.size() || !shiftable(out[j].cls)) { i = j; continue; }
        const int64_t a = out[i].start, b = out[j - 1].end;
        bool ok = double(b - a) < maxSec * sr;
        if (ok && noiseGuard)
        {
            std::vector<double> hf;
            double gdb = -200;
            for (int64_t f = a / F.hop; f * F.hop < b && f < int64_t(F.hf.size()); ++f) hf.push_back(F.hf[size_t(f)]), gdb = std::max(gdb, F.db[size_t(f)]);
            auto nb = [&](int64_t p0, int64_t p1) {
                double m = -200;
                for (int64_t f = std::max<int64_t>(0, p0 / F.hop); f * F.hop < p1 && f < int64_t(F.db.size()); ++f) m = std::max(m, F.db[size_t(f)]);
                return m;
            };
            const double l = nb(a - int64_t(0.03 * sr), a), r = nb(b, b + int64_t(0.03 * sr));
            ok = pct(hf, 50) < 0.25 || gdb < std::min(l, r) - 12;
        }
        if (ok)
            for (size_t k = i; k < j; ++k) out[k].cls = SegmentClass::Voiced;
        i = j;
    }
    return coalesce(out);
}

struct Variant
{
    std::string tag, what;
    int seg = 0;               ///< 0 production; 1 periodic relabel; 2 merge gaps (guarded); 3 merge all gaps; 4 = 1+2
    GrainEngineDebugOptions dbg{};
};

/// Output-side metrics in [a, b): pitch correctness (output re-tracked vs input f0 x ratio) and
/// envelope ripple (2 ms level of out minus in, minus its 30 ms moving average).
struct OutMetrics
{
    double shifted = 0, unshifted = 0, other = 0; ///< shares of frames voiced in both
    double ripple = 0, events = 0;                ///< dB rms; > 3 dB deviations per second
};

OutMetrics outMetrics(const std::vector<float>& in, const std::vector<float>& y, const PitchTrack& trIn, const PitchTrack& trOut,
                      double sr, double cents, int64_t a, int64_t b)
{
    OutMetrics M;
    size_t nS = 0, nU = 0, nO = 0;
    for (size_t f = 0; f < trIn.frames.size() && f < trOut.frames.size(); ++f)
    {
        const int64_t p = trIn.frames[f].samplePos;
        if (p < a || p >= b || !trIn.frames[f].voiced || !trOut.frames[f].voiced) continue;
        const double d = 1200 * std::log2(trOut.frames[f].hz / trIn.frames[f].hz);
        if (std::fabs(d - cents) < 50) ++nS;
        else if (std::fabs(d) < 50) ++nU;
        else ++nO;
    }
    const double tot = std::max<size_t>(1, nS + nU + nO);
    M.shifted = nS / tot, M.unshifted = nU / tot, M.other = nO / tot;
    const int64_t w = int64_t(0.010 * sr);
    std::vector<double> d, act;
    for (int64_t c = a; c + w <= b && c + w <= int64_t(y.size()); c += w)
    {
        double ei = 0, eo = 0;
        for (int64_t t = c; t < c + w; ++t) ei += double(in[size_t(t)]) * in[size_t(t)], eo += double(y[size_t(t)]) * y[size_t(t)];
        const double di = 10 * std::log10(ei / w + 1e-20), dout = 10 * std::log10(eo / w + 1e-20);
        d.push_back(dout - di);
        act.push_back(di > -40 ? 1 : 0);
    }
    const int K = 5; // +/- 50 ms
    double ss = 0, cnt = 0, ev = 0;
    for (size_t i = 0; i < d.size(); ++i)
    {
        if (!act[i]) continue;
        double m = 0, c = 0;
        for (int k = -K; k <= K; ++k)
        {
            const long j = long(i) + k;
            if (j >= 0 && j < long(d.size()) && act[size_t(j)]) m += d[size_t(j)], c += 1;
        }
        const double e = d[i] - m / c;
        ss += e * e, cnt += 1, ev += std::fabs(e) > 3;
    }
    M.ripple = cnt ? std::sqrt(ss / cnt) : 0;
    M.events = ev / (double(b - a) / sr);
    return M;
}

void writeCut(const fs::path& p, const AudioBuffer& b, int64_t a, int64_t e)
{
    AudioBuffer o;
    o.sampleRate = b.sampleRate;
    o.channels = b.channels;
    o.data.resize(b.data.size());
    for (size_t c = 0; c < b.data.size(); ++c)
        o.data[c].assign(b.data[c].begin() + long(std::max<int64_t>(0, a)), b.data[c].begin() + long(std::min<int64_t>(int64_t(b.data[c].size()), e)));
    writeWav(p.string(), o, 24);
}
} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> ids = {"p01", "p02", "p04", "p05"};
    double cents = 200.0, winSec = 2.5;
    int perFile = 3;
    std::string outName = "diag_v3", only;
    double probeA = -1, probeB = -1;
    std::vector<double> fixedAt; ///< passage starts (s) instead of searching (keeps step-0 passages after a change)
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
        else if (a.rfind("--cents=", 0) == 0) cents = std::stod(a.substr(8));
        else if (a.rfind("--out=", 0) == 0) outName = a.substr(6);
        else if (a.rfind("--variants=", 0) == 0) only = "," + a.substr(11) + ",";
        else if (a.rfind("--passages=", 0) == 0) perFile = std::stoi(a.substr(11));
        else if (a.rfind("--at=", 0) == 0)
        {
            std::string v = a.substr(5), tok;
            for (size_t p = 0; p <= v.size(); ++p)
                if (p == v.size() || v[p] == ',') { if (!tok.empty()) fixedAt.push_back(std::stod(tok)); tok.clear(); }
                else tok += v[p];
        }
        else if (a.rfind("--probe=", 0) == 0) { probeA = std::stod(a.substr(8)); probeB = std::stod(a.substr(a.find(',') + 1)); }
        else { std::fprintf(stderr, "usage: hvda_fastpass [--ids=p01,p02] [--cents=200] [--out=diag_v3] [--variants=base,segP] [--passages=3]\n"); return 2; }
    }
    if (outName.empty() || outName.find('/') != std::string::npos || outName.find("..") != std::string::npos)
    {
        std::fprintf(stderr, "--out takes a plain folder name under tools/spike/out/\n");
        return 2;
    }
    const fs::path inDir = "tools/spike/out/preview", outDir = fs::path("tools/spike/out") / outName;
    fs::create_directories(outDir);
    char cl[16];
    std::snprintf(cl, sizeof cl, "%+gc", cents);

    std::vector<Variant> variants;
    auto add = [&](std::string tag, std::string what, int seg, GrainEngineDebugOptions d = {}) { variants.push_back({tag, what, seg, d}); };
    add("base", "production engine and segmentation", 0);
    add("segP", "periodic (aligned NCC >= 0.6, HF < 0.25) frames of rigid segments next to voice relabelled Voiced", 1);
    add("gapS", "rigid gaps < 60 ms between shiftable runs relabelled Voiced unless noise (HF >= 0.25 and not 12 dB down)", 2);
    add("gapAll", "every rigid gap < 60 ms between shiftable runs relabelled Voiced (upper bound; shifts consonants)", 3);
    { GrainEngineDebugOptions d; d.edgeGrainCap = true; add("grainCap", "grain source reads capped to the region (no reach into the neighbour)", 0, d); }
    { GrainEngineDebugOptions d; d.levelKernelHalfSec = 0.004; add("lvl4", "level-match smoothing +/-4 ms instead of +/-12.5 ms", 0, d); }
    { GrainEngineDebugOptions d; d.disableLevelMatch = true; add("nolvl", "level match off", 0, d); }
    { GrainEngineDebugOptions d; d.crossfadeSec = 0.002; add("zone2", "join crossfade 2 ms instead of 5 ms", 0, d); }
    { GrainEngineDebugOptions d; d.crossfadeSec = 0.010; add("zone10", "join crossfade 10 ms", 0, d); }
    { GrainEngineDebugOptions d; d.edgeGrainCap = true; add("combo", "segP + gapS + grainCap", 4, d); }

    std::FILE* md = std::fopen((outDir / "fastpass.md").string().c_str(), "a");
    for (const auto& id : ids)
    {
        const fs::path src = inDir / (id + "__orig.wav");
        if (!fs::exists(src)) { std::printf("%s: missing\n", id.c_str()); continue; }
        const AudioBuffer in = readWav(src.string());
        const double sr = in.sampleRate;
        const auto mono = midOf(in);
        const size_t len = mono.size();
        Analysis A;
        A.track = trackPitch(mono.data(), len, sr);
        A.segs = classifySegments(mono.data(), len, sr, A.track);
        A.marks = findPitchMarks(mono.data(), len, sr, A.track, A.segs, &A.runs);
        const Frames F = frameFeatures(mono, sr, A.track);
        const double dur = double(len) / sr;
        if (probeA >= 0)
        {
            for (size_t f = 0; f < A.track.frames.size(); ++f)
            {
                const auto& fr = A.track.frames[f];
                const double t = double(fr.samplePos) / sr;
                if (t < probeA || t > probeB) continue;
                std::printf("%.3f %-4s hz %6.1f conf %.2f voiced %d per %.2f hf %.2f db %.1f\n", t, cn(classAt(A.segs, fr.samplePos)), fr.hz, fr.confidence,
                            int(fr.voiced), F.per[std::min(f, F.per.size() - 1)], F.hf[std::min(f, F.hf.size() - 1)], F.db[std::min(f, F.db.size() - 1)]);
            }
            continue;
        }

        // ---- fastest passages: shiftable-run onsets per second in a sliding window ----
        const auto runs = shiftRuns(A.segs);
        std::vector<std::pair<double, double>> cand; // (rate, start s)
        for (double t = 0; t + winSec <= dur; t += 0.25)
        {
            int c = 0;
            for (auto [a, b] : runs) c += double(a) / sr >= t && double(a) / sr < t + winSec;
            cand.push_back({c / winSec, t});
        }
        std::sort(cand.begin(), cand.end(), [](auto& x, auto& y) { return x.first > y.first || (x.first == y.first && x.second < y.second); });
        std::vector<std::pair<double, double>> pass;
        for (auto& c : cand)
        {
            bool overlap = false;
            for (auto& p : pass) overlap = overlap || std::fabs(p.second - c.second) < winSec;
            if (!overlap) pass.push_back(c);
            if (int(pass.size()) == perFile) break;
        }
        if (!fixedAt.empty())
        {
            pass.clear();
            for (double t : fixedAt)
            {
                int c = 0;
                for (auto [ra, rb] : runs) c += double(ra) / sr >= t && double(ra) / sr < t + winSec;
                pass.push_back({c / winSec, t});
            }
        }
        std::sort(pass.begin(), pass.end(), [](auto& x, auto& y) { return x.second < y.second; });

        std::fprintf(md, "\n## %s (%.1f s, %.0f Hz) — whole-file shiftable runs/s %.2f\n", id.c_str(), dur, sr, runs.size() / dur);
        writeWav((outDir / (id + "__orig.wav")).string(), in, 24);

        // ---- per-variant whole renders ----
        std::map<std::string, AudioBuffer> outs;
        std::map<std::string, std::vector<Segment>> vsegs;
        std::map<std::string, GrainEngineDebugStats> vstats;
        std::map<std::string, std::vector<PitchMarkRunInfo>> vruns;
        for (const auto& v : variants)
        {
            if (!only.empty() && only.find("," + v.tag + ",") == std::string::npos && v.tag != "base") continue;
            std::vector<Segment> segs = A.segs;
            if (v.seg == 1 || v.seg == 4) segs = relabelPeriodic(segs, F, sr, 0.6);
            if (v.seg == 2 || v.seg == 4) segs = mergeGaps(segs, F, sr, 0.060, true);
            if (v.seg == 3) segs = mergeGaps(segs, F, sr, 0.060, false);
            std::vector<PitchMarkRunInfo> rr;
            const PitchMarks marks = v.seg ? findPitchMarks(mono.data(), len, sr, A.track, segs, &rr) : A.marks;
            if (!v.seg) rr = A.runs;
            GrainEngine eng(sr);
            GrainEngineDebugStats st;
            GrainEngineDebugOptions d = v.dbg;
            d.stats = &st;
            eng.setDebugOptions(d);
            PitchMap pm;
            pm.cents = {{0, float(cents)}};
            TimeMap tm;
            AudioBuffer out;
            eng.process(in, marks, segs, pm, tm, out, 0, eng.outputLength(in, segs, pm, tm));
            writeWav((outDir / (id + "__" + v.tag + "_" + cl + ".wav")).string(), out, 24);
            outs[v.tag] = std::move(out);
            vsegs[v.tag] = segs;
            vstats[v.tag] = std::move(st);
            vruns[v.tag] = rr;
            std::printf("%s %s rendered\n", id.c_str(), v.tag.c_str());
            std::fflush(stdout);
        }
        // Reference: the v2 preview render (production before task 6.7), if present; level/pitch metrics only.
        {
            const fs::path v2 = fs::path("tools/spike/out/preview_v2") / (id + "__" + cl + ".wav");
            if (fs::exists(v2))
            {
                AudioBuffer r = readWav(v2.string());
                for (auto& ch : r.data) ch.resize(len, 0.f);
                outs["v2ref"] = std::move(r);
            }
        }
        std::map<std::string, PitchTrack> trOut;
        std::map<std::string, std::vector<float>> yOut;
        for (auto& [tag, o] : outs)
        {
            yOut[tag] = midOf(o);
            trOut[tag] = trackPitch(yOut[tag].data(), yOut[tag].size(), sr);
        }

        auto passageReport = [&](const char* label, int64_t a, int64_t b) {
            const double pd = double(b - a) / sr;
            const auto& segs = A.segs;
            // segments
            std::string seglist;
            int nSw = 0;
            std::vector<double> swT;
            for (size_t i = 0; i < segs.size(); ++i)
            {
                if (segs[i].end <= a || segs[i].start >= b) continue;
                char buf[64];
                std::snprintf(buf, sizeof buf, "%s%.0f ", cn(segs[i].cls), 1000.0 * double(segs[i].end - segs[i].start) / sr);
                seglist += buf;
                if (i > 0 && shiftable(segs[i].cls) != shiftable(segs[i - 1].cls) && segs[i].start >= a) ++nSw, swT.push_back(double(segs[i].start) / sr);
            }
            std::vector<double> sp;
            for (size_t i = 1; i < swT.size(); ++i) sp.push_back(1000 * (swT[i] - swT[i - 1]));
            int lt100 = 0;
            for (double s : sp) lt100 += s < 100;
            // shiftable run lengths in periods, gaps between runs
            std::vector<double> runMs, runPer;
            std::string gaps;
            int gapsLtGrain = 0, nGaps = 0;
            double perUnv = 0, perBr = 0;
            for (size_t k = 0; k < runs.size(); ++k)
            {
                auto [ra, rb] = runs[k];
                if (rb <= a || ra >= b) continue;
                const double hz = nearestHz(A.track, (ra + rb) / 2, 0.2);
                runMs.push_back(1000.0 * double(rb - ra) / sr);
                if (hz > 0) runPer.push_back(double(rb - ra) / (sr / hz));
                if (k + 1 < runs.size() && runs[k + 1].first < b)
                {
                    const int64_t ga = rb, gb = runs[k + 1].first;
                    ++nGaps;
                    const double P = hz > 0 ? sr / hz : 0.008 * sr;
                    gapsLtGrain += double(gb - ga) < 1.25 * P;
                    // gap content
                    double pmed = 0, hmed = 0, dmax = -200, trk = 0, n = 0;
                    std::vector<double> pv, hv;
                    for (int64_t f = ga / F.hop; f * F.hop < gb && f < int64_t(F.per.size()); ++f)
                        pv.push_back(F.per[size_t(f)]), hv.push_back(F.hf[size_t(f)]), dmax = std::max(dmax, F.db[size_t(f)]), trk += F.trk[size_t(f)], n += 1;
                    pmed = pct(pv, 50), hmed = pct(hv, 50);
                    std::string cls;
                    for (size_t i = 0; i < segs.size(); ++i)
                        if (segs[i].end > ga && segs[i].start < gb) cls += std::string(cls.empty() ? "" : "+") + cn(segs[i].cls);
                    char buf[200];
                    std::snprintf(buf, sizeof buf, "    %7.3f %4.0f ms %-12s per %.2f hf %.2f lvl %5.1f trk %3.0f%%\n", double(ga) / sr,
                                  1000.0 * double(gb - ga) / sr, cls.c_str(), pmed, hmed, dmax, n ? 100 * trk / n : 0.0);
                    gaps += buf;
                }
            }
            for (int64_t f = a / F.hop; f * F.hop < b && f < int64_t(F.per.size()); ++f)
            {
                const auto c = classAt(segs, f * F.hop);
                if (F.per[size_t(f)] >= 0.6 && F.hf[size_t(f)] < 0.25)
                    (c == SegmentClass::Unvoiced ? perUnv : c == SegmentClass::Breath ? perBr : perBr) += c == SegmentClass::Unvoiced || c == SegmentClass::Breath ? double(F.hop) / sr : 0.0;
            }
            // marks
            const auto& st = vstats["base"];
            int gapM = 0, edgeM = 0, real = 0;
            for (const auto& r : st.regions)
                if (r.shift && r.b > a && r.a < b) gapM += r.gapMarks, edgeM += r.edgeMarks, real += r.realMarks;
            double gl = 0, tot = 0;
            for (const auto& r : A.runs)
                if (r.hasVoiced && r.hi > a && r.lo < b)
                {
                    const double o = double(std::min(r.hi, b) - std::max(r.lo, a));
                    tot += o, gl += r.glottal ? o : 0;
                }
            std::vector<double> gsm, step;
            for (size_t i = 0; i < st.gains.size(); ++i)
            {
                if (st.gains[i].t < a || st.gains[i].t >= b) continue;
                gsm.push_back(20 * std::log10(st.gains[i].smoothed));
                if (i > 0 && st.gains[i - 1].t >= a) step.push_back(std::fabs(20 * std::log10(st.gains[i].smoothed / st.gains[i - 1].smoothed)));
            }
            std::vector<double> rawDb;
            for (const auto& g : st.gains)
                if (g.t >= a && g.t < b) rawDb.push_back(20 * std::log10(std::max(1e-6, g.raw)));
            std::fprintf(md, "\n### %s %s %.2f-%.2f s\n\n", id.c_str(), label, double(a) / sr, double(b) / sr);
            std::fprintf(md, "- segments: %s\n", seglist.c_str());
            std::fprintf(md, "- shiftable runs: %zu (%.1f/s), length ms p10/p50 %.0f/%.0f, periods p10/p50 %.1f/%.1f; runs < 5 periods: %d\n", runMs.size(),
                         runMs.size() / pd, pct(runMs, 10), pct(runMs, 50), pct(runPer, 10), pct(runPer, 50),
                         int(std::count_if(runPer.begin(), runPer.end(), [](double p) { return p < 5; })));
            std::fprintf(md, "- switches %d (%.1f/s), spacing ms p10/p50 %.0f/%.0f, < 100 ms: %d\n", nSw, nSw / pd, pct(sp, 10), pct(sp, 50), lt100);
            std::fprintf(md, "- gaps between runs %d; shorter than a grain half (1.25 P): %d; periodic (>=0.6, HF<0.25) time in Unv/Br: %.3f s\n", nGaps, gapsLtGrain, perUnv + perBr);
            std::fprintf(md, "- marks: real %d, gap %d, edge %d; glottal share %.0f%%\n", real, gapM, edgeM, tot ? 100 * gl / tot : 0.0);
            std::fprintf(md, "- level gain dB p1/p50/p99 %.2f/%.2f/%.2f; step p50/p99 %.2f/%.2f; raw p1/p99 %.2f/%.2f\n", pct(gsm, 1), pct(gsm, 50), pct(gsm, 99),
                         pct(step, 50), pct(step, 99), pct(rawDb, 1), pct(rawDb, 99));
            std::fprintf(md, "- rigid gaps (start, len, classes, median periodicity, median HF fraction, max level dBFS, tracker-voiced %%):\n\n```\n%s```\n\n", gaps.c_str());
            if (std::string(label) == "whole")
            {
                std::fprintf(md, "- periodic voice left rigid, per segment next to shiftable (start, len, class, periodic s, mean level of periodic frames, prev|next):\n\n```\n");
                for (size_t i = 0; i < segs.size(); ++i)
                {
                    const auto& sg = segs[i];
                    if (sg.cls != SegmentClass::Unvoiced && sg.cls != SegmentClass::Breath) continue;
                    if (!((i > 0 && shiftable(segs[i - 1].cls)) || (i + 1 < segs.size() && shiftable(segs[i + 1].cls)))) continue;
                    double pt = 0, lv = 0;
                    for (int64_t f = (sg.start + F.hop - 1) / F.hop; f * F.hop < sg.end && f < int64_t(F.per.size()); ++f)
                        if (F.per[size_t(f)] >= 0.6 && F.hf[size_t(f)] < 0.25 && F.db[size_t(f)] > -40) pt += double(F.hop) / sr, lv += F.db[size_t(f)];
                    if (pt < 0.02) continue;
                    std::fprintf(md, "%7.3f %5.0f ms %-4s per %.3f s lvl %5.1f  %s|%s\n", double(sg.start) / sr, 1000.0 * double(sg.end - sg.start) / sr, cn(sg.cls), pt,
                                 lv / (pt * sr / F.hop), i ? cn(segs[i - 1].cls) : "-", i + 1 < segs.size() ? cn(segs[i + 1].cls) : "-");
                }
                std::fprintf(md, "```\n\n- gap marks (pos s, run mode, run crest/clarity, local tracker hz):\n\n```\n");
                for (double g : vstats["base"].gapMarkPos)
                {
                    const PitchMarkRunInfo* ri = nullptr;
                    for (const auto& r : A.runs)
                        if (g >= double(r.lo) && g < double(r.hi)) ri = &r;
                    std::fprintf(md, "%7.3f %s crest %.2f clar %.2f hz %.1f\n", g / sr, ri ? (ri->glottal ? "glottal" : "fallback") : "?", ri ? ri->medianCrest : 0.0,
                                 ri ? ri->medianClarity : 0.0, A.track.hzAt(int64_t(g)));
                }
                std::fprintf(md, "```\n\n");
            }
            std::fprintf(md, "| variant | tracker: shifted %% | unshifted %% | other %% | 10 ms level dev rms dB | level glitches > 3 dB /s | switches/s | periodic voice left rigid s |\n|---|---|---|---|---|---|---|---|\n");
            for (auto& [tag, y] : yOut)
            {
                const auto M = outMetrics(mono, y, A.track, trOut[tag], sr, cents, a, b);
                int sw = 0;
                const auto& vs = vsegs[tag];
                for (size_t i = 1; i < vs.size(); ++i)
                    sw += vs[i].start >= a && vs[i].start < b && shiftable(vs[i].cls) != shiftable(vs[i - 1].cls);
                if (tag == "v2ref")
                {
                    std::fprintf(md, "| %s | %.1f | %.1f | %.1f | %.2f | %.1f | - | - |\n", tag.c_str(), 100 * M.shifted, 100 * M.unshifted, 100 * M.other, M.ripple, M.events);
                    continue;
                }
                double perRigid = 0;
                for (int64_t f = a / F.hop; f * F.hop < b && f < int64_t(F.per.size()); ++f)
                    perRigid += (F.per[size_t(f)] >= 0.6 && F.hf[size_t(f)] < 0.25 && F.db[size_t(f)] > -40 && rigid(classAt(vs, f * F.hop))) ? double(F.hop) / sr : 0.0;
                std::fprintf(md, "| %s | %.1f | %.1f | %.1f | %.2f | %.1f | %.1f | %.3f |\n", tag.c_str(), 100 * M.shifted, 100 * M.unshifted, 100 * M.other, M.ripple,
                             M.events, sw / pd, perRigid);
            }
            std::fflush(md);
        };
        for (size_t k = 0; k < pass.size(); ++k)
        {
            const int64_t a = int64_t(pass[k].second * sr), b = std::min<int64_t>(int64_t(len), a + int64_t(winSec * sr));
            char label[32];
            std::snprintf(label, sizeof label, "fast%zu (%.1f runs/s)", k + 1, pass[k].first);
            passageReport(label, a, b);
            char nm[32];
            std::snprintf(nm, sizeof nm, "fast%zu", k + 1);
            writeCut(outDir / (id + "_" + nm + "__orig.wav"), in, a, b);
            for (auto& [tag, o] : outs) writeCut(outDir / (id + "_" + nm + "__" + tag + "_" + cl + ".wav"), o, a, b);
        }
        passageReport("whole", 0, int64_t(len));
    }
    std::fclose(md);
    return 0;
}
