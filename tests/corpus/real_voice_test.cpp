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
    const std::map<std::string, Pins> pins = {
        {"p02", {0.80, 3.36, 0.392}},
        {"p04", {0.55, 2.67, 0.242}},
        {"p05", {0.80, 2.80, 0.298}},
    };
    for (const auto& [id, path] : corpus)
    {
        const auto pin = pins.find(id);
        if (pin == pins.end())
            continue;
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
        CHECK(withinShare >= 0.95);
        CHECK(crest >= pin->second.minCrest);
        CHECK(repetition <= pin->second.maxRepetition);
    }
}
