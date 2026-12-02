// Corpus regression on real (internal-only) vocals. Reads tests/corpus.local.json (git-ignored) and
// SKIPs when it is absent. Only anonymised phrase IDs appear here; no audio is committed.
//
// tests/corpus.local.json:  { "real_voice": { "p02": "/abs/path.wav", "p04": "...", "p05": "..." } }
//
// Each file is analysed like the listening tools do (leading digital silence skipped, first 20 s,
// mid of all channels), then rendered at +200 c with production settings.
#include <catch2/catch_test_macros.hpp>

#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace hvda;

namespace
{
constexpr double kPi = 3.14159265358979323846;

/// Minimal reader for the flat {"real_voice": {"id": "path", ...}} object (no escapes beyond \\ and \").
std::map<std::string, std::string> readRealVoiceCorpus(const std::string& path)
{
    std::map<std::string, std::string> out;
    std::ifstream f(path);
    if (!f)
        return out;
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string s = ss.str();
    const auto sec = s.find("\"real_voice\"");
    if (sec == std::string::npos)
        return out;
    size_t i = s.find('{', sec);
    const size_t end = s.find('}', i);
    const auto str = [&](size_t& p) {
        std::string v;
        p = s.find('"', p);
        if (p == std::string::npos || p >= end)
            return v;
        for (++p; p < s.size() && s[p] != '"'; ++p)
            v += (s[p] == '\\' && p + 1 < s.size()) ? s[++p] : s[p];
        ++p;
        return v;
    };
    while (i != std::string::npos && i < end)
    {
        const std::string k = str(i);
        if (k.empty())
            break;
        const std::string v = str(i);
        out[k] = v;
    }
    return out;
}

SegmentClass classAt(const std::vector<Segment>& segs, int64_t p)
{
    auto it = std::upper_bound(segs.begin(), segs.end(), p, [](int64_t v, const Segment& s) { return v < s.start; });
    return it == segs.begin() ? SegmentClass::Silence : (it - 1)->cls;
}

int64_t edgeDist(const std::vector<Segment>& segs, int64_t p)
{
    auto it = std::upper_bound(segs.begin(), segs.end(), p, [](int64_t v, const Segment& s) { return v < s.start; });
    if (it == segs.begin())
        return 0;
    --it;
    return std::min(p - it->start, it->end - p);
}

struct Excerpt
{
    AudioBuffer in;
    std::vector<float> mono;
};

Excerpt loadExcerpt(const std::string& path, double seconds)
{
    const AudioBuffer full = readWav(path);
    size_t first = 0;
    while (first < full.frames())
    {
        bool nz = false;
        for (const auto& ch : full.data)
            nz = nz || ch[first] != 0.f;
        if (nz)
            break;
        ++first;
    }
    const size_t len = std::min(full.frames() - first, static_cast<size_t>(seconds * full.sampleRate));
    Excerpt e;
    e.in.sampleRate = full.sampleRate;
    e.in.channels = full.channels;
    e.in.data.resize(full.data.size());
    for (size_t c = 0; c < full.data.size(); ++c)
        e.in.data[c].assign(full.data[c].begin() + static_cast<long>(first), full.data[c].begin() + static_cast<long>(first + len));
    e.mono.assign(len, 0.f);
    for (size_t i = 0; i < len; ++i)
    {
        double s = 0.0;
        for (const auto& ch : e.in.data)
            s += ch[i];
        e.mono[i] = static_cast<float>(s / static_cast<double>(e.in.data.size()));
    }
    return e;
}

std::vector<float> midOf(const AudioBuffer& b)
{
    std::vector<float> m(b.frames(), 0.f);
    for (size_t i = 0; i < m.size(); ++i)
    {
        double s = 0.0;
        for (const auto& ch : b.data)
            s += ch[i];
        m[i] = static_cast<float>(s / static_cast<double>(b.data.size()));
    }
    return m;
}

/// Two cascaded RBJ band-passes (as tools/spike/diagnose.cpp).
std::vector<float> bandpass(const std::vector<float>& x, double sr, double lo, double hi)
{
    std::vector<float> y = x;
    const double f0 = std::sqrt(lo * hi), bw = std::log2(hi / lo);
    const double w0 = 2 * kPi * f0 / sr, al = std::sin(w0) * std::sinh(std::log(2.0) / 2 * bw * w0 / std::sin(w0));
    const double a0 = 1 + al, b0 = al / a0, b2 = -al / a0, a1 = -2 * std::cos(w0) / a0, a2 = (1 - al) / a0;
    for (int pass = 0; pass < 2; ++pass)
    {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& v : y)
        {
            const double in = v, o = b0 * in + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = in;
            y2 = y1;
            y1 = o;
            v = static_cast<float>(o);
        }
    }
    return y;
}

double median(std::vector<double> v)
{
    if (v.empty())
        return NAN;
    std::sort(v.begin(), v.end());
    const double idx = 0.5 * static_cast<double>(v.size() - 1);
    const size_t i = static_cast<size_t>(std::floor(idx));
    const double f = idx - static_cast<double>(i);
    return i + 1 < v.size() ? v[i] * (1 - f) + v[i + 1] * f : v[i];
}

/// Pulse sharpness ("HF crest", diagnosis-real-voice.md): median peak/RMS of the 1-5 kHz band per
/// 20 ms frame inside Voiced segments (at least one frame from the segment edges).
double hfCrest(const std::vector<float>& y, const std::vector<Segment>& segs, double sr)
{
    const auto b = bandpass(y, sr, 1000, 5000);
    const auto w = static_cast<int64_t>(0.020 * sr);
    std::vector<double> cr;
    for (int64_t c = 0; c + w < static_cast<int64_t>(b.size()); c += w)
    {
        if (classAt(segs, c + w / 2) != SegmentClass::Voiced || edgeDist(segs, c + w / 2) < w)
            continue;
        double pk = 0, ss = 0;
        for (int64_t t = c; t < c + w; ++t)
        {
            pk = std::max(pk, static_cast<double>(std::fabs(b[static_cast<size_t>(t)])));
            ss += static_cast<double>(b[static_cast<size_t>(t)]) * b[static_cast<size_t>(t)];
        }
        if (ss > 0)
            cr.push_back(pk / std::sqrt(ss / static_cast<double>(w)));
    }
    return median(cr);
}

/// Period repetition, independent of the pitch-mark picker under test: the output is re-analysed
/// with the tracker and segmenter only; consecutive periods are taken from a tracker-f0 grid (anchored
/// at each shiftable run's start) and compared at their best alignment (+/- 1/3 period, Hann-weighted
/// NCC). Returns the share of periodic pairs (best NCC >= 0.5) that are near-identical (> 0.99).
double periodRepetition(const std::vector<float>& y, double sr)
{
    const PitchTrack tr = trackPitch(y.data(), y.size(), sr);
    const auto segs = classifySegments(y.data(), y.size(), sr, tr);
    const auto shiftableCls = [](SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; };
    const auto period = [&](double p) {
        double hz = tr.hzAt(static_cast<int64_t>(p));
        if (hz <= 0 && !tr.frames.empty())
        {
            const int64_t i0 = std::clamp<int64_t>((static_cast<int64_t>(p) - tr.frames.front().samplePos) / tr.hop, 0,
                                                   static_cast<int64_t>(tr.frames.size()) - 1);
            const int64_t maxK = static_cast<int64_t>(0.2 * sr) / tr.hop + 1;
            for (int64_t k = 0; k <= maxK && hz <= 0; ++k)
                for (int64_t s : {i0 - k, i0 + k})
                    if (hz <= 0 && s >= 0 && s < static_cast<int64_t>(tr.frames.size()) && tr.frames[static_cast<size_t>(s)].voiced)
                        hz = tr.frames[static_cast<size_t>(s)].hz;
        }
        return hz > 0 ? sr / hz : 0.0;
    };
    std::vector<int64_t> m;
    for (size_t s = 0; s < segs.size();)
    {
        if (!shiftableCls(segs[s].cls))
        {
            ++s;
            continue;
        }
        size_t e = s + 1;
        while (e < segs.size() && shiftableCls(segs[e].cls))
            ++e;
        const int64_t lo = segs[s].start, hi = segs[e - 1].end;
        for (double p = static_cast<double>(lo); p < static_cast<double>(hi);)
        {
            if (classAt(segs, static_cast<int64_t>(p)) == SegmentClass::Voiced)
            {
                const auto v = static_cast<int64_t>(std::llround(p));
                if (m.empty() || v - m.back() >= 8)
                    m.push_back(v);
            }
            const double P = period(p);
            if (P <= 0)
                break;
            p += P;
        }
        s = e;
    }
    const auto n = static_cast<int64_t>(y.size());
    const auto maxP = static_cast<int64_t>(sr / 60);
    size_t pairs = 0, rep = 0;
    for (size_t i = 0; i + 1 < m.size(); ++i)
    {
        if (classAt(segs, m[i]) != SegmentClass::Voiced || classAt(segs, m[i + 1]) != SegmentClass::Voiced)
            continue;
        const int64_t P = m[i + 1] - m[i];
        if (P < 8 || P > maxP)
            continue;
        const int64_t half = P / 2, maxOff = P / 3;
        if (m[i] - half - maxOff < 0 || m[i + 1] + half + maxOff >= n)
            continue;
        double best = -1.0;
        for (int64_t o = -maxOff; o <= maxOff; ++o)
        {
            double xy = 0, xx = 0, yy = 0;
            for (int64_t t = -half; t < half; ++t)
            {
                const double w = 0.5 + 0.5 * std::cos(kPi * static_cast<double>(t) / static_cast<double>(half));
                const double a = y[static_cast<size_t>(m[i] + t)] * w, b = y[static_cast<size_t>(m[i + 1] + t + o)] * w;
                xy += a * b;
                xx += a * a;
                yy += b * b;
            }
            if (xx > 0 && yy > 0)
                best = std::max(best, xy / std::sqrt(xx * yy));
        }
        if (best < 0.5)
            continue;
        ++pairs;
        rep += best > 0.99;
    }
    return pairs ? static_cast<double>(rep) / static_cast<double>(pairs) : NAN;
}

struct Pins
{
    double minGlottal;     ///< glottal-mode share of voiced-run time
    double minCrest;       ///< HF crest at +200 c
    double maxRepetition;  ///< period repetition at +200 c
    double minWithin = 0.95; ///< intervals within +/-15 % of the tracker period
};
} // namespace

TEST_CASE("corpus_real_voice_marks", "[corpus]")
{
    const auto corpus = readRealVoiceCorpus(std::string(HVDA_TESTS_SOURCE_DIR) + "/corpus.local.json");
    if (corpus.empty())
        SKIP("tests/corpus.local.json absent (internal corpus not available)");

    // Pins (task-6.6 report). Glottal share: >= 80 % on p02 (rap); p04 is pinned at what its residual
    // supports (see the report: its residual has no consistent per-period pulse in ~40 % of its runs,
    // forced glottal marks there misalign 26 % of periods vs 7 % for the fallback). Pulse sharpness:
    // no worse than the owner-preferred renders (min of iso9 force-glottal / iso5 3-period, diagnosis
    // HF crest: p02 3.81 / 3.36, p04 2.67 / 2.73, p05 2.97 / 2.80). Period repetition: no worse than
    // those renders (max of iso9 / iso5) on the picker-independent metric above, measured on the
    // same excerpts: p02 39.2 / 30.9 %, p04 20.4 / 24.2 %, p05 29.8 / 20.4 %.
    // Task 6.7 re-pin (p04 only): the segmenter now recovers p04's rough, dark voice the tracker left
    // unvoiced (it stayed unshifted between shifted syllables). Those stretches join runs whose residual
    // is not pulsed, so glottal share fell 0.598 -> 0.470 and intervals within 15 % 0.958 -> 0.949
    // (recovered frames follow scoops the tracker's bridged period does not). The perceptual proxies the
    // glottal pin protects improved: crest 2.671 -> 2.722, repetition 0.227 -> 0.209.
    const std::map<std::string, Pins> pins = {
        {"p02", {0.80, 3.36, 0.392}},
        {"p04", {0.45, 2.67, 0.242, 0.945}},
        {"p05", {0.80, 2.80, 0.298}},
    };
    int evaluated = 0;
    for (const auto& [id, path] : corpus)
    {
        const auto pin = pins.find(id);
        if (pin == pins.end())
            continue;
        ++evaluated;
        CAPTURE(id);
        const Excerpt ex = loadExcerpt(path, 20.0);
        const double sr = ex.in.sampleRate;
        const size_t len = ex.mono.size();
        const PitchTrack track = trackPitch(ex.mono.data(), len, sr);
        const auto segs = classifySegments(ex.mono.data(), len, sr, track);
        std::vector<PitchMarkRunInfo> runs;
        const PitchMarks marks = findPitchMarks(ex.mono.data(), len, sr, track, segs, &runs);

        double glottal = 0.0, total = 0.0;
        for (const auto& r : runs)
            if (r.hasVoiced)
            {
                total += static_cast<double>(r.hi - r.lo);
                glottal += r.glottal ? static_cast<double>(r.hi - r.lo) : 0.0;
            }
        const double glottalShare = total > 0 ? glottal / total : 0.0;

        size_t intervals = 0, within = 0;
        for (size_t i = 0; i + 1 < marks.marks.size(); ++i)
        {
            const int64_t m0 = marks.marks[i], m1 = marks.marks[i + 1];
            if (classAt(segs, m0) != SegmentClass::Voiced || classAt(segs, m1) != SegmentClass::Voiced)
                continue;
            const double hz = track.hzAt((m0 + m1) / 2);
            if (hz <= 0)
                continue;
            ++intervals;
            within += std::fabs(static_cast<double>(m1 - m0) / (sr / hz) - 1.0) <= 0.15;
        }
        const double withinShare = intervals ? static_cast<double>(within) / static_cast<double>(intervals) : 0.0;

        GrainEngine engine(sr);
        PitchMap pm;
        pm.cents = {{0, 200.0f}};
        TimeMap tm;
        AudioBuffer out;
        engine.process(ex.in, marks, segs, pm, tm, out, 0, engine.outputLength(ex.in, segs, pm, tm));
        const auto y = midOf(out);
        const double crest = hfCrest(y, segs, sr);
        const double repetition = periodRepetition(y, sr);

        std::printf("METRIC corpus %s glottal %.3f within15 %.4f (n=%zu) crest+200 %.3f repetition+200 %.4f\n", id.c_str(),
                    glottalShare, withinShare, intervals, crest, repetition);
        CAPTURE(glottalShare, withinShare, crest, repetition);
        CHECK(glottalShare >= pin->second.minGlottal);
        CHECK(withinShare >= pin->second.minWithin);
        CHECK(crest >= pin->second.minCrest);
        CHECK(repetition <= pin->second.maxRepetition);
    }
    if (evaluated == 0)
        FAIL("tests/corpus.local.json lists none of the pinned ids (p02, p04, p05): nothing was evaluated");
}

namespace
{
/// Aligned periodicity per hop frame (as tools/spike/fastpass.cpp): NCC of the 3 kHz-lowpassed input at
/// the nearest tracked f0 (within 150 ms; best lag in 0.85-1.15 periods, then chunks of half a period
/// each re-aligned within +/-4 %, sums pooled), plus the HF fraction (> 3 kHz) and 10 ms level.
struct FrameFeatures
{
    std::vector<double> per, hf, db;
};

std::vector<float> biquad(const std::vector<float>& x, double sr, double fc, bool high)
{
    const double w0 = 2 * kPi * std::min(fc, 0.4 * sr) / sr, al = std::sin(w0) / (2 * 0.7071067811865476), cw = std::cos(w0);
    const double a0 = 1 + al;
    const double b0 = high ? (1 + cw) / 2 / a0 : (1 - cw) / 2 / a0, b1 = high ? -(1 + cw) / a0 : (1 - cw) / a0, b2 = b0;
    const double a1 = -2 * cw / a0, a2 = (1 - al) / a0;
    std::vector<float> y(x.size());
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double v = x[i], o = b0 * v + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1, x1 = v, y2 = y1, y1 = o;
        y[i] = static_cast<float>(o);
    }
    return y;
}

double nearestHz(const PitchTrack& tr, int64_t p, double reachSec)
{
    if (tr.frames.empty())
        return 0;
    const int64_t i0 = std::clamp<int64_t>((p - tr.frames.front().samplePos) / tr.hop, 0, static_cast<int64_t>(tr.frames.size()) - 1);
    const int64_t maxK = static_cast<int64_t>(reachSec * tr.sampleRate) / tr.hop + 1;
    for (int64_t k = 0; k <= maxK; ++k)
        for (int64_t s : {i0 - k, i0 + k})
            if (s >= 0 && s < static_cast<int64_t>(tr.frames.size()) && tr.frames[static_cast<size_t>(s)].voiced)
                return tr.frames[static_cast<size_t>(s)].hz;
    return 0;
}

FrameFeatures frameFeatures(const std::vector<float>& x, double sr, const PitchTrack& tr)
{
    FrameFeatures F;
    const auto lp = biquad(x, sr, 3000, false), hp = biquad(x, sr, 3000, true);
    const auto n = static_cast<int64_t>(x.size());
    const int64_t hop = tr.hop, nf = n / hop, w10 = static_cast<int64_t>(0.010 * sr);
    for (int64_t f = 0; f < nf; ++f)
    {
        const int64_t c = f * hop;
        double e = 0, h = 0;
        for (int64_t t = std::max<int64_t>(0, c - w10 / 2); t < std::min(n, c + w10 / 2); ++t)
            e += static_cast<double>(x[static_cast<size_t>(t)]) * x[static_cast<size_t>(t)],
                h += static_cast<double>(hp[static_cast<size_t>(t)]) * hp[static_cast<size_t>(t)];
        F.db.push_back(10 * std::log10(e / static_cast<double>(w10) + 1e-20));
        F.hf.push_back(e > 1e-20 ? h / e : 0);
        const double hz = nearestHz(tr, c, 0.150);
        double r = 0;
        if (hz > 0)
        {
            const double P = sr / hz;
            const auto win = static_cast<int64_t>(std::ceil(std::max(0.015 * sr, 2.5 * P)));
            const int64_t w0 = c - win / 2, w1 = c + win / 2;
            const auto lo = static_cast<int64_t>(std::floor(0.85 * P)), hi = static_cast<int64_t>(std::ceil(1.15 * P));
            if (w0 >= 0 && w1 + hi < n)
            {
                const auto sums = [&](int64_t lag, int64_t i0, int64_t i1, double& xy, double& xx, double& yy) {
                    xy = xx = yy = 0;
                    for (int64_t i = i0; i < i1; ++i)
                    {
                        const double a = lp[static_cast<size_t>(i)], b = lp[static_cast<size_t>(i + lag)];
                        xy += a * b, xx += a * a, yy += b * b;
                    }
                };
                double xy, xx, yy, best = -2;
                int64_t bl = lo;
                for (int64_t L = lo; L <= hi; ++L)
                {
                    sums(L, w0, w1 - L, xy, xx, yy);
                    const double q = xx * yy > 0 ? xy / std::sqrt(xx * yy) : 0;
                    if (q > best)
                        best = q, bl = L;
                }
                const int64_t usable = (w1 - bl) - w0;
                const int64_t chunks = std::max<int64_t>(1, std::lround(2.0 * (static_cast<double>(w1 - w0) / P - 1.0)));
                const int64_t jl = std::max<int64_t>(1, static_cast<int64_t>(0.04 * P));
                double pxy = 0, pxx = 0, pyy = 0;
                for (int64_t k = 0; k < chunks; ++k)
                {
                    const int64_t i0 = w0 + usable * k / chunks, i1 = w0 + usable * (k + 1) / chunks;
                    double bq = -2, bxy = 0, bxx = 0, byy = 0;
                    for (int64_t L = bl - jl; L <= bl + jl; ++L)
                    {
                        sums(L, i0, i1, xy, xx, yy);
                        const double q = xx * yy > 0 ? xy / std::sqrt(xx * yy) : 0;
                        if (q > bq)
                            bq = q, bxy = xy, bxx = xx, byy = yy;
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

struct FastPins
{
    double maxPeriodicRigidSec; ///< periodic voice in Unvoiced/Breath segments next to shiftable ones
    double maxSwitchesPerSec;   ///< shiftable<->rigid switches per second (whole excerpt)
    int maxFastGapMarks;        ///< interpolated (missed-mark) virtual marks inside the fast passages
    std::vector<double> passages; ///< fastest-delivery passage starts (s), 2.5 s each (tools/spike/fastpass)
};
} // namespace

TEST_CASE("corpus_fast_delivery", "[corpus]")
{
    const auto corpus = readRealVoiceCorpus(std::string(HVDA_TESTS_SOURCE_DIR) + "/corpus.local.json");
    if (corpus.empty())
        SKIP("tests/corpus.local.json absent (internal corpus not available)");
    // Task 6.7 pins (30 s excerpts, as the listening previews; measured, small margin). Fast passages:
    // the three 2.5 s windows with the most shiftable-run onsets per second on the v2 analysis
    // (hvda_fastpass, diag_v3). v2 (c3e3a11) measured here: periodic voice left rigid next to shifted
    // voice 2.50 / 1.90 / 3.68 / 2.23 s, switches 4.43 / 4.10 / 3.63 / 2.73 per s, fast-passage gap
    // marks 0 / 0 / 14 / 2 (p01 / p02 / p04 / p05). Task 6.7: 0.99 / 0.99 / 1.42 / 1.03 s, 3.30 / 3.17 /
    // 1.97 / 2.00 per s, 0 / 0 / 10 / 3. The rest of the periodic-rigid time is partly periodic
    // frames inside consonant clusters and phrase-end segments (see the task 6.7 report). Gap marks:
    // none on the rap takes; p04's are a -42 dBFS tail where the tracker locks onto the 5th harmonic,
    // p05's isolated missed marks on sung ~880 Hz notes (bridged by the engine) — pinned, not zero.
    // Fix round 1 (rule #1 outranks these numbers): recovery reach capped at 60 ms and kept above the
    // fry range, the short-gap merge only across silence or periodic frames, and the fry tests on the
    // pre-recovery labels give 1.03 / 1.09 / 2.16 / 1.07 s, 3.37 / 3.43 / 2.43 / 2.00 per s, 0 / 0 / 14
    // / 3; p02's switch rate and p04 re-pinned (p04's gap marks are back at the v2 count).
    // Task 6.8 (zero-tolerance consonant guards, design #1 outranks these numbers): boundary refinement
    // no longer shrinks consonants and quiet dips must be periodic chunk by chunk, so frames whose
    // periodicity is not proven stay rigid: 1.435 / 1.475 / 2.435 / 1.589 s, 3.43 / 3.50 / 2.50 / 2.07
    // per s, 0 / 0 / 14 / 3 (re-pinned; the frames added have the same periodicity distribution on this
    // metric's lenient measure as the rigid frames before, mean 0.75-0.80, ~20 % >= 0.9).
    const std::map<std::string, FastPins> pins = {
        {"p01", {1.45, 3.45, 0, {12.75, 15.25, 20.75}}},
        {"p02", {1.50, 3.5, 0, {12.75, 15.75, 26.25}}},
        {"p04", {2.45, 2.5, 14, {9.00, 18.75, 26.50}}},
        {"p05", {1.60, 2.1, 3, {1.75, 7.75, 11.25}}},
    };
    int evaluated = 0;
    for (const auto& [id, path] : corpus)
    {
        const auto pin = pins.find(id);
        if (pin == pins.end())
            continue;
        ++evaluated;
        CAPTURE(id);
        const Excerpt ex = loadExcerpt(path, 30.0);
        const double sr = ex.in.sampleRate;
        const size_t len = ex.mono.size();
        const double dur = static_cast<double>(len) / sr;
        const PitchTrack track = trackPitch(ex.mono.data(), len, sr);
        const auto segs = classifySegments(ex.mono.data(), len, sr, track);
        const PitchMarks marks = findPitchMarks(ex.mono.data(), len, sr, track, segs);
        const FrameFeatures F = frameFeatures(ex.mono, sr, track);
        const auto isShift = [](SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; };

        double periodicRigid = 0.0;
        for (size_t i = 0; i < segs.size(); ++i)
        {
            const auto& sg = segs[i];
            if (sg.cls != SegmentClass::Unvoiced && sg.cls != SegmentClass::Breath)
                continue;
            if (!((i > 0 && isShift(segs[i - 1].cls)) || (i + 1 < segs.size() && isShift(segs[i + 1].cls))))
                continue;
            for (int64_t f = (sg.start + track.hop - 1) / track.hop; f * track.hop < sg.end && f < static_cast<int64_t>(F.per.size()); ++f)
            {
                const auto fi = static_cast<size_t>(f);
                if (F.per[fi] >= 0.6 && F.hf[fi] < 0.25 && F.db[fi] > -40.0)
                    periodicRigid += static_cast<double>(track.hop) / sr;
            }
        }
        int switches = 0;
        for (size_t i = 1; i < segs.size(); ++i)
            switches += isShift(segs[i].cls) != isShift(segs[i - 1].cls);
        const double switchRate = switches / dur;

        GrainEngine engine(sr);
        GrainEngineDebugStats stats;
        GrainEngineDebugOptions dbg;
        dbg.stats = &stats;
        engine.setDebugOptions(dbg);
        PitchMap pm;
        pm.cents = {{0, 200.0f}};
        TimeMap tm;
        AudioBuffer out;
        engine.process(ex.in, marks, segs, pm, tm, out, 0, engine.outputLength(ex.in, segs, pm, tm));
        int fastGapMarks = 0;
        for (double t0 : pin->second.passages)
        {
            const auto a = static_cast<int64_t>(t0 * sr), b = static_cast<int64_t>((t0 + 2.5) * sr);
            for (double g : stats.gapMarkPos)
                fastGapMarks += g >= static_cast<double>(a) && g < static_cast<double>(b);
        }
        std::printf("METRIC corpus_fast %s periodicRigid %.3f s switches %.2f /s fastGapMarks %d\n", id.c_str(), periodicRigid, switchRate,
                    fastGapMarks);
        CAPTURE(periodicRigid, switchRate, fastGapMarks);
        CHECK(periodicRigid <= pin->second.maxPeriodicRigidSec);
        CHECK(switchRate <= pin->second.maxSwitchesPerSec);
        CHECK(fastGapMarks <= pin->second.maxFastGapMarks);
    }
    if (evaluated == 0)
        FAIL("tests/corpus.local.json lists none of the pinned ids (p01, p02, p04, p05): nothing was evaluated");
}

TEST_CASE("corpus_subrange_equals_whole", "[corpus]")
{
    // Sub-range determinism on real voice (design #16; task 6.7 fix round 1): the 30 s excerpt is
    // classified whole and in 0.6 s sub-ranges every 0.245 s (the track covers everything, so the only
    // difference is the segmenter's own label context). Mismatching ranges and the summed mismatching
    // time must not exceed base c3e3a11 (which already differs where a decision run longer than the
    // context crosses a range edge, see Segments.h). Task 6.8: with fry pulses glottal, p02's base range
    // at 19.6 s no longer differs; refinement no longer shrinking consonants keeps a frame-level
    // difference where refinement used to hide it: p01's two base ranges (11.0 s and 28.4 s, creak runs
    // longer than the context) grow from 0.102 to 0.142 s, and p02 gains a 2 ms difference at 18.13 s
    // (a range-start boundary refined over a context-clipped neighbour). Times are compared with half a
    // millisecond of slack (summed sample counts in double, well under one 1 ms refinement step).
    const auto corpus = readRealVoiceCorpus(std::string(HVDA_TESTS_SOURCE_DIR) + "/corpus.local.json");
    if (corpus.empty())
        SKIP("tests/corpus.local.json absent (internal corpus not available)");
    struct SubPins
    {
        int maxRanges;
        double maxSec;
    };
    const std::map<std::string, SubPins> pins = {
        {"p01", {2, 0.142}}, {"p02", {1, 0.002}}, {"p04", {0, 0.0}}, {"p05", {0, 0.0}}}; // base: 2 / 0.102, 1 / 0.0525, 0, 0
    constexpr double kSecSlack = 0.0005;
    int evaluated = 0;
    for (const auto& [id, path] : corpus)
    {
        const auto pin = pins.find(id);
        if (pin == pins.end())
            continue;
        ++evaluated;
        CAPTURE(id);
        const Excerpt ex = loadExcerpt(path, 30.0);
        const double sr = ex.in.sampleRate;
        const auto len = static_cast<int64_t>(ex.mono.size());
        const PitchTrack track = trackPitch(ex.mono.data(), ex.mono.size(), sr);
        const auto whole = classifySegments(ex.mono.data(), ex.mono.size(), sr, track);
        int ranges = 0;
        double sec = 0.0;
        const auto step = static_cast<int64_t>(0.245 * sr), width = static_cast<int64_t>(0.6 * sr);
        for (int64_t rs = 0; rs + width <= len; rs += step)
        {
            const auto sub = classifySegments(ex.mono.data(), ex.mono.size(), sr, track, 0, rs, rs + width);
            int64_t bad = 0;
            // Sweep both segmentations over [rs, rs + width).
            size_t i = 0, j = 0;
            int64_t pos = rs;
            while (i < whole.size() && whole[i].end <= pos)
                ++i;
            while (pos < rs + width && i < whole.size() && j < sub.size())
            {
                while (j < sub.size() && sub[j].end <= pos)
                    ++j;
                if (j >= sub.size())
                    break;
                const int64_t next = std::min({whole[i].end, sub[j].end, rs + width});
                if (whole[i].cls != sub[j].cls)
                    bad += next - pos;
                pos = next;
                if (whole[i].end <= pos)
                    ++i;
            }
            if (bad > 0)
            {
                ++ranges;
                sec += static_cast<double>(bad) / sr;
            }
        }
        std::printf("METRIC corpus_subrange %s mismatching ranges %d, %.3f s\n", id.c_str(), ranges, sec);
        CAPTURE(ranges, sec);
        CHECK(ranges <= pin->second.maxRanges);
        CHECK(sec <= pin->second.maxSec + kSecSlack);
    }
    if (evaluated == 0)
        FAIL("tests/corpus.local.json lists none of the pinned ids (p01, p02, p04, p05): nothing was evaluated");
}
