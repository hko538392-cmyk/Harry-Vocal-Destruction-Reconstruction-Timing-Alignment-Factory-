#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/align/DtwSpike.h>
#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Maps.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace sig = hvda::signals;
using hvda::AlignParams;
using hvda::AlignStats;
using hvda::AudioBuffer;
using hvda::Segment;
using hvda::SegmentClass;
using hvda::TimeMap;

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr std::array<std::array<double, 3>, 3> kVowels = {{{700.0, 1200.0, 2600.0}, {300.0, 2300.0, 3000.0}, {500.0, 900.0, 2500.0}}};

/// Set HVDA_PRINT_METRICS=1 to log measured values (used for the task report).
void metric(const std::string& label, double sr, double value)
{
    if (std::getenv("HVDA_PRINT_METRICS"))
        std::printf("METRIC %-48s sr=%-6.0f %.4f\n", label.c_str(), sr, value);
}

/// One syllable: [gap silence][breath + 60 ms silence][unvoiced consonant][vowel]; zero lengths are skipped.
/// The content defaults depend only on the syllable index (consonant seed 1 + i, vowel colour i % 3,
/// unity gain), so two takes built from the same list differ only in timing; seed / fScale / gainDb
/// override them for a non-identical dub. A silent syllable is rendered as silence of the same length.
struct Syl
{
    double gap = 0.0, breath = 0.0, cons = 0.0, vowel = 0.15, f0 = 220.0;
    uint32_t seed = 0;   ///< consonant noise seed (0: 1 + index)
    double fScale = 1.0; ///< F1 and F2 multiplier
    double gainDb = 0.0; ///< level of consonant and vowel
    double attack = 0.0; ///< raised-cosine fade-in of the vowel, seconds (onset truth = vowel start)
    bool silent = false;
};

/// Syllables followed by a gap at least this long end a phrase (their vowel end is a release).
constexpr double kPhraseGapSec = 0.15;

struct Take
{
    AudioBuffer buf;
    std::vector<int64_t> onsets; ///< exact vowel start samples (construction truth; -1 for a silent syllable)
    std::vector<int64_t> ends;   ///< exact vowel end samples (-1 for a silent syllable)
    std::vector<Segment> segs;
};

AudioBuffer scaledTo(AudioBuffer b, double rms)
{
    double e = 0.0;
    for (float s : b.data[0])
        e += static_cast<double>(s) * s;
    const double cur = std::sqrt(e / static_cast<double>(b.frames()));
    for (float& s : b.data[0])
        s = static_cast<float>(s * (rms / cur));
    return b;
}

Take build(double sr, double lead, const std::vector<Syl>& syls, double tail = 0.3)
{
    Take t;
    t.buf = sig::silence(lead, sr);
    auto append = [&](const AudioBuffer& p) { t.buf = sig::concat({t.buf, p}); };
    for (size_t i = 0; i < syls.size(); ++i)
    {
        const Syl& s = syls[i];
        if (s.silent)
        {
            append(sig::silence(s.gap + (s.breath > 0.0 ? s.breath + 0.06 : 0.0) + s.cons + s.vowel, sr));
            t.onsets.push_back(-1);
            t.ends.push_back(-1);
            continue;
        }
        const float g = static_cast<float>(std::pow(10.0, s.gainDb / 20.0));
        auto gained = [g](AudioBuffer b) {
            for (float& v : b.data[0])
                v *= g;
            return b;
        };
        if (s.gap > 0.0)
            append(sig::silence(s.gap, sr));
        if (s.breath > 0.0)
        {
            append(scaledTo(sig::noiseBurst(s.breath, sr, 0.5, 100u + static_cast<uint32_t>(i)), std::pow(10.0, -45.0 / 20.0)));
            append(sig::silence(0.06, sr));
        }
        if (s.cons > 0.0)
            append(gained(sig::noiseBurst(s.cons, sr, 0.3, s.seed ? s.seed : 1u + static_cast<uint32_t>(i), 4000.0)));
        t.onsets.push_back(static_cast<int64_t>(t.buf.frames()));
        auto f = kVowels[i % kVowels.size()];
        f[0] *= s.fScale;
        f[1] *= s.fScale;
        auto v = gained(sig::vowel(s.f0, f, s.vowel, sr));
        const auto na = static_cast<size_t>(std::llround(s.attack * sr));
        for (size_t k = 0; k < na && k < v.frames(); ++k)
            v.data[0][k] *= static_cast<float>(0.5 - 0.5 * std::cos(kPi * static_cast<double>(k) / static_cast<double>(na)));
        append(v);
        t.ends.push_back(static_cast<int64_t>(t.buf.frames()));
    }
    append(sig::silence(tail, sr));
    const float* x = t.buf.data[0].data();
    const auto track = hvda::trackPitch(x, t.buf.frames(), sr);
    t.segs = hvda::classifySegments(x, t.buf.frames(), sr, track);
    return t;
}

/// The dub: same syllables with vowel onsets moved by deltas[i] seconds. Consonants keep their length.
/// Inside a phrase the vowel before each onset absorbs the change (a rigid-consonant time warp); at a
/// phrase boundary (gap >= kPhraseGapSec) the gap absorbs it, so the phrase-final vowel keeps its length
/// and its release moves with its own onset (as a singer's would).
std::vector<Syl> warped(const std::vector<Syl>& syls, const std::vector<double>& deltas, double& lead)
{
    std::vector<Syl> d = syls;
    lead += deltas[0];
    for (size_t i = 0; i + 1 < d.size(); ++i)
    {
        if (syls[i + 1].gap >= kPhraseGapSec)
            d[i + 1].gap += deltas[i + 1] - deltas[i];
        else
            d[i].vowel += deltas[i + 1] - deltas[i];
    }
    return d;
}

/// A non-identical dub of the same syllables: its own consonant noise, F1/F2 shifted 10-15 %, f0 up
/// 1-3 semitones (varying per syllable), the level 3-6 dB off (varying per syllable) and a vowel attack
/// of 0-15 ms (varying per syllable; the guide's is 5 ms where the fixture sets guideAttack), so the
/// classifier's onset latency differs between the takes.
std::vector<Syl> otherSinger(std::vector<Syl> syls)
{
    const double attack[5] = {0.0, 0.015, 0.008, 0.012, 0.003};
    const double fScale[6] = {0.87, 1.12, 0.90, 1.15, 0.88, 1.13};
    const double semis[7] = {1.0, 2.5, 1.5, 3.0, 2.0, 1.2, 2.8};
    const double gain[7] = {-3.0, 4.0, -6.0, 5.0, -4.0, 3.0, 6.0};
    for (size_t i = 0; i < syls.size(); ++i)
    {
        syls[i].seed = 1000u + static_cast<uint32_t>(i);
        syls[i].fScale = fScale[i % 6];
        syls[i].f0 *= std::pow(2.0, semis[i % 7] / 12.0);
        syls[i].gainDb = gain[i % 7];
        syls[i].attack = attack[i % 5];
    }
    return syls;
}

struct Pair
{
    Take guide, dub;
};

/// dubSyls defaults to syls (identical content); pass otherSinger(syls) etc. for a different dub.
Pair makePair(double sr, const std::vector<Syl>& syls, const std::vector<double>& deltas, double lead = 0.3,
              const std::vector<Syl>* dubSyls = nullptr, double tail = 0.3)
{
    double dubLead = lead;
    const auto d = warped(dubSyls ? *dubSyls : syls, deltas, dubLead);
    return {build(sr, lead, syls, tail), build(sr, dubLead, d, tail)};
}

struct Result
{
    TimeMap map;
    AlignStats st;
};

Result align(const Pair& p, int tolMs, std::vector<std::pair<int64_t, int64_t>> anchors = {})
{
    AlignParams prm;
    prm.toleranceMs = tolMs;
    prm.hardAnchors = std::move(anchors);
    Result r;
    r.map = hvda::alignDub(p.guide.buf, p.dub.buf, p.guide.segs, p.dub.segs, prm, &r.st);
    return r;
}

double onsetErrMs(const TimeMap& m, const Pair& p, size_t i)
{
    return 1000.0 * (m.outAtExact(static_cast<double>(p.dub.onsets[i])) - static_cast<double>(p.guide.onsets[i])) /
           p.guide.buf.sampleRate;
}

/// Checks every onset is within maxMs; logs max and mean |error|.
void checkOnsets(const Result& r, const Pair& p, const std::string& label, double maxMs, size_t skip = size_t(-1))
{
    const double sr = p.guide.buf.sampleRate;
    REQUIRE(p.guide.onsets.size() == p.dub.onsets.size());
    double mx = 0.0, sum = 0.0;
    int n = 0;
    for (size_t i = 0; i < p.dub.onsets.size(); ++i)
    {
        if (i == skip || p.dub.onsets[i] < 0 || p.guide.onsets[i] < 0)
            continue;
        const double e = onsetErrMs(r.map, p, i);
        CAPTURE(label, sr, i, e);
        CHECK(std::fabs(e) < maxMs);
        mx = std::max(mx, std::fabs(e));
        sum += std::fabs(e);
        ++n;
    }
    metric(label + " onset err max ms", sr, mx);
    metric(label + " onset err mean ms", sr, n ? sum / n : 0.0);
}

void checkMonotonic(const TimeMap& m)
{
    REQUIRE(!m.srcToOut.empty());
    for (size_t i = 1; i < m.srcToOut.size(); ++i)
    {
        CAPTURE(i, m.srcToOut[i - 1].first, m.srcToOut[i - 1].second, m.srcToOut[i].first, m.srcToOut[i].second);
        CHECK(m.srcToOut[i].first > m.srcToOut[i - 1].first);
        CHECK(m.srcToOut[i].second > m.srcToOut[i - 1].second);
    }
}

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

/// Every knot interval inside a shiftable (Voiced/Creak) run of the dub has a slope in [0.5, 2] (the
/// header's warp limits; 1 % slack for integer rounding of the knots).
void checkSlopes(const TimeMap& m, const std::vector<Segment>& segs)
{
    std::vector<std::pair<int64_t, int64_t>> runs; // shiftable runs
    for (const auto& s : segs)
    {
        if (!shiftable(s.cls))
            continue;
        if (!runs.empty() && runs.back().second == s.start)
            runs.back().second = s.end;
        else
            runs.emplace_back(s.start, s.end);
    }
    for (size_t i = 1; i < m.srcToOut.size(); ++i)
    {
        const auto& a = m.srcToOut[i - 1];
        const auto& b = m.srcToOut[i];
        for (const auto& r : runs)
            if (a.first >= r.first && b.first <= r.second)
            {
                const double slope = static_cast<double>(b.second - a.second) / static_cast<double>(b.first - a.first);
                CAPTURE(a.first, b.first, slope);
                CHECK(slope >= 0.5 * 0.99);
                CHECK(slope <= 2.0 * 1.01);
            }
    }
}

/// Phrase-end (release) error: out(dub vowel end) - guide vowel end, for each phrase-final syllable (the
/// last one, or one followed by a gap >= kPhraseGapSec in the guide). Checks |error| <= maxMs.
void checkReleases(const TimeMap& m, const Pair& p, const std::vector<Syl>& guideSyls, const std::string& label,
                   double maxMs)
{
    const double sr = p.guide.buf.sampleRate;
    double mx = 0.0;
    for (size_t i = 0; i < guideSyls.size(); ++i)
    {
        const bool final = i + 1 == guideSyls.size() || guideSyls[i + 1].gap >= kPhraseGapSec;
        if (!final || p.guide.ends[i] < 0 || p.dub.ends[i] < 0)
            continue;
        const double e = 1000.0 * (m.outAtExact(static_cast<double>(p.dub.ends[i])) - static_cast<double>(p.guide.ends[i])) / sr;
        CAPTURE(label, i, e);
        CHECK(std::fabs(e) <= maxMs);
        metric(label + " release err ms (syl " + std::to_string(i) + ")", sr, e);
        mx = std::max(mx, std::fabs(e));
    }
    metric(label + " release err max ms", sr, mx);
}

/// Slope exactly 1 across every rigid (Silence/Breath/Unvoiced) dub segment: the same offset at its
/// start, its end and at every knot inside it.
void checkRigid(const TimeMap& m, const std::vector<Segment>& segs)
{
    for (const auto& s : segs)
    {
        if (shiftable(s.cls))
            continue;
        const double off = m.outAtExact(static_cast<double>(s.start)) - static_cast<double>(s.start);
        CAPTURE(s.start, s.end, static_cast<int>(s.cls));
        CHECK(m.outAtExact(static_cast<double>(s.end)) - static_cast<double>(s.end) == off);
        for (const auto& k : m.srcToOut)
            if (k.first > s.start && k.first < s.end)
                CHECK(static_cast<double>(k.second - k.first) == off);
    }
}

void checkCost(const AlignStats& st, double sr, const std::string& label)
{
    const double bound = static_cast<double>(st.dubFrames) * (2.0 * st.bandFrames + 1.0) * 1.1;
    CAPTURE(st.cellsVisited, st.dubFrames, st.bandFrames, bound);
    CHECK(st.cellsVisited > 0);
    CHECK(static_cast<double>(st.cellsVisited) <= bound);
    metric(label + " cells visited", sr, static_cast<double>(st.cellsVisited));
    metric(label + " cells bound N(2r+1)1.1", sr, bound);
    metric(label + " onsets snapped", sr, st.onsetsSnapped);
    metric(label + " onsets from path only", sr, st.onsetsUnsnapped);
}

/// 12 syllables (~250 ms each), some without a consonant, for the smooth-warp fixtures.
std::vector<Syl> phrase(double f0 = 220.0)
{
    std::vector<Syl> s;
    for (int i = 0; i < 12; ++i)
    {
        Syl y;
        y.f0 = f0;
        y.gap = (i % 3 == 2) ? 0.09 : 0.04;
        y.cons = (i % 3 == 2) ? 0.0 : 0.05;
        y.vowel = 0.16;
        s.push_back(y);
    }
    return s;
}

/// Smooth known warp: +/- 40 ms sinusoid over the guide's onset times.
std::vector<double> smoothWarp(double sr, const std::vector<Syl>& syls, double amp = 0.040)
{
    const Take g = build(sr, 0.3, syls);
    std::vector<double> d;
    for (int64_t on : g.onsets)
        d.push_back(amp * std::sin(2.0 * kPi * (static_cast<double>(on) / sr) / 1.6));
    return d;
}

/// The guide's own vowel attack for the non-identical fixtures (5 ms everywhere).
std::vector<Syl> guideAttack(std::vector<Syl> syls)
{
    for (auto& y : syls)
        y.attack = 0.005;
    return syls;
}

std::vector<double> ms(std::initializer_list<double> v)
{
    std::vector<double> o;
    for (double x : v)
        o.push_back(x * 0.001);
    return o;
}
} // namespace

TEST_CASE("dtw_identity_guard", "[align]")
{
    const double sr = 48000.0;
    const auto syls = phrase();
    const Pair p = makePair(sr, syls, std::vector<double>(syls.size(), 0.0));
    const Result r = align(p, 25);
    CHECK(r.st.globalOffset == 0);
    checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
    for (const auto& k : r.map.srcToOut)
        CHECK(k.first == k.second);
    for (size_t i = 0; i < p.dub.onsets.size(); ++i)
        CHECK(onsetErrMs(r.map, p, i) == 0.0);
    checkCost(r.st, sr, "identity");
}

TEST_CASE("dtw_recovers_known_warp", "[align]")
{
    // The band must cover the warp: a +/-40 ms curve needs toleranceMs > 40 (25 would clamp it).
    for (double sr : {44100.0, 48000.0, 96000.0})
    {
        const auto syls = phrase();
        const Pair p = makePair(sr, syls, smoothWarp(sr, syls));
        const Result r = align(p, 50);
        checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "known_warp", 5.0);
        checkCost(r.st, sr, "known_warp");
    }
}

TEST_CASE("dtw_respects_tolerance", "[align]")
{
    const double sr = 48000.0;
    std::vector<Syl> syls(8, Syl{0.06, 0.0, 0.05, 0.20, 220.0});
    SECTION("60 ms local misalignment, tolerance 25: the warp around the global offset never exceeds 25 ms")
    {
        auto d = std::vector<double>(syls.size(), 0.0);
        d[4] = 0.060;
        const Pair p = makePair(sr, syls, d);
        const Result r = align(p, 25);
        CHECK(std::llabs(r.st.globalOffset) <= static_cast<int64_t>(0.001 * sr));
        const double tolS = 0.025 * sr;
        checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
        double worst = 0.0;
        for (int64_t x = 0; x < static_cast<int64_t>(p.dub.buf.frames()); x += 48)
            worst = std::max(worst, std::fabs(r.map.outAtExact(static_cast<double>(x)) - static_cast<double>(x) -
                                              static_cast<double>(r.st.globalOffset)));
        for (const auto& k : r.map.srcToOut)
            worst = std::max(worst, std::fabs(static_cast<double>(k.second - k.first - r.st.globalOffset)));
        metric("tolerance worst |warp| ms", sr, 1000.0 * worst / sr);
        CHECK(worst <= tolS + 0.5);
        // The displaced syllable is pulled toward the guide, but never beyond the tolerance (60 - 25 ms).
        const double e4 = onsetErrMs(r.map, p, 4);
        metric("tolerance displaced onset err ms", sr, e4);
        CHECK(e4 >= 35.0 - 0.5);
        CHECK(e4 <= 40.0);
        // Material that is already aligned (syllables 5-6) gets no spurious interior warp.
        for (const auto& k : r.map.srcToOut)
            if (k.first >= p.dub.onsets[5] && k.first <= p.dub.onsets[7])
            {
                CAPTURE(k.first, p.dub.onsets[5], p.dub.onsets[6]);
                CHECK(k.second - k.first == r.st.globalOffset);
            }
        checkOnsets(r, p, "tolerance_others", 5.0, 4);
        checkRigid(r.map, p.dub.segs);
        checkCost(r.st, sr, "tolerance");
    }
    SECTION("a take 60 ms late overall is absorbed by the global offset; the band then fits the local jitter")
    {
        auto d = ms({60, 70, 50, 60, 70, 50, 60, 60});
        const Pair p = makePair(sr, syls, d);
        const Result r = align(p, 25);
        metric("tolerance global offset ms", sr, 1000.0 * static_cast<double>(r.st.globalOffset) / sr);
        CHECK(std::fabs(static_cast<double>(r.st.globalOffset) + 0.060 * sr) <= 0.010 * sr);
        checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "tolerance_global", 5.0);
    }
}

TEST_CASE("dtw_hard_anchor_exact", "[align]")
{
    const double sr = 48000.0;
    std::vector<Syl> syls(8, Syl{0.06, 0.0, 0.05, 0.20, 220.0});
    const Pair p = makePair(sr, syls, ms({0, 10, -10, 5, -5, 10, 0, -10}));
    const auto at = [&](double sec) { return static_cast<int64_t>(std::llround(sec * sr)); };
    const std::vector<std::pair<int64_t, int64_t>> anchors = {
        {p.dub.onsets[3], p.guide.onsets[3] + at(0.007)},                       // a voiced onset, 7 ms off the snap
        {p.dub.onsets[5] + at(0.1), p.guide.onsets[5] + at(0.1) + at(0.004)},   // inside a vowel
        {p.dub.onsets[6] - at(0.025), p.guide.onsets[6] - at(0.025) + at(0.003)}, // inside a consonant
    };
    const Result r = align(p, 25, anchors);
    for (const auto& a : anchors)
    {
        CAPTURE(a.first, a.second);
        CHECK(r.map.outAt(a.first) == a.second);
        CHECK(r.map.outAtExact(static_cast<double>(a.first)) == static_cast<double>(a.second));
    }
    checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
    checkRigid(r.map, p.dub.segs);
    checkCost(r.st, sr, "anchor");
    // Anchors pin the map without breaking the alignment elsewhere (the path passes through them).
    CHECK(std::fabs(onsetErrMs(r.map, p, 3) - 7.0) < 0.05);
    CHECK(std::fabs(onsetErrMs(r.map, p, 6) - 3.0) < 0.05); // its consonant carries the anchor's offset
    for (size_t i : {size_t(0), size_t(1), size_t(2), size_t(4), size_t(5), size_t(7)})
    {
        CAPTURE(i);
        CHECK(std::fabs(onsetErrMs(r.map, p, i)) < 5.0);
    }
}

TEST_CASE("dtw_consonant_rigid", "[align]")
{
    const double sr = 48000.0;
    const auto syls = phrase();
    const Pair p = makePair(sr, syls, smoothWarp(sr, syls));
    const Result r = align(p, 50);
    checkRigid(r.map, p.dub.segs);

    // Render the dub through the map: every unvoiced burst is copied unchanged (bit for bit outside the
    // engine's 5 ms join crossfades) at a single offset, so its duration is unchanged.
    const float* x = p.dub.buf.data[0].data();
    const auto track = hvda::trackPitch(x, p.dub.buf.frames(), sr);
    const auto marks = hvda::findPitchMarks(x, p.dub.buf.frames(), sr, track, p.dub.segs);
    hvda::GrainEngine eng(sr);
    AudioBuffer out;
    eng.process(p.dub.buf, marks, p.dub.segs, hvda::PitchMap{}, r.map, out, 0,
                eng.outputLength(p.dub.buf, p.dub.segs, hvda::PitchMap{}, r.map));
    const int64_t zone = static_cast<int64_t>(std::ceil(0.005 * sr)) + 2;
    int bursts = 0;
    for (const auto& s : p.dub.segs)
    {
        if (s.cls != SegmentClass::Unvoiced || s.end - s.start < 4 * zone)
            continue;
        ++bursts;
        const int64_t o = r.map.outAt(s.start);
        CHECK(r.map.outAt(s.end) - o == s.end - s.start);
        int64_t mismatches = 0;
        for (int64_t k = s.start + zone; k < s.end - zone; ++k)
            if (o - s.start + k < static_cast<int64_t>(out.frames()) &&
                out.data[0][static_cast<size_t>(o - s.start + k)] != p.dub.buf.data[0][static_cast<size_t>(k)])
                ++mismatches;
        CAPTURE(s.start, s.end, o);
        CHECK(mismatches == 0);
    }
    CHECK(bursts >= 6);
}

TEST_CASE("dtw_fast_rap", "[align]")
{
    // Harry's priority: 10 syllables of 85 ms voice behind 35 ms unvoiced consonants, dub jittered
    // +/-30 ms per syllable (the band must cover the jitter: tolerance 40).
    for (double sr : {44100.0, 48000.0})
    {
        std::vector<Syl> syls(10, Syl{0.0, 0.0, 0.035, 0.085, 220.0});
        const Pair p = makePair(sr, syls, ms({0, 30, 0, -30, 0, 30, 15, -15, -30, 0}));
        const Result r = align(p, 40);
        checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "fast_rap", 5.0);
        checkCost(r.st, sr, "fast_rap");
    }
}

TEST_CASE("dtw_noise_only_no_warp", "[align]")
{
    const double sr = 48000.0;
    // Noise never drives warping: with no voiced content the map is the identity, also when the dub's
    // burst sits 30 ms later than the guide's (the global offset comes from voiced content only).
    for (double dubLateSec : {0.0, 0.030})
    {
        DYNAMIC_SECTION("noise-only takes, dub burst " << dubLateSec * 1000.0 << " ms late: identity map")
        {
            Pair p;
            for (Take* t : {&p.guide, &p.dub})
            {
                const double lead = 0.3 + (t == &p.dub ? dubLateSec : 0.0);
                t->buf = sig::concat({sig::silence(lead, sr), sig::noiseBurst(1.0, sr, 0.3, t == &p.guide ? 11u : 12u, 4000.0),
                                      sig::silence(0.6 - lead, sr)});
                const auto track = hvda::trackPitch(t->buf.data[0].data(), t->buf.frames(), sr);
                t->segs = hvda::classifySegments(t->buf.data[0].data(), t->buf.frames(), sr, track);
            }
            const Result r = align(p, 25);
            REQUIRE(!r.map.srcToOut.empty());
            checkMonotonic(r.map);
            checkRigid(r.map, p.dub.segs);
            CHECK(r.st.globalOffset == 0);
            int64_t bad = 0;
            for (int64_t x = 0; x <= static_cast<int64_t>(p.dub.buf.frames()); x += 7)
                if (r.map.outAtExact(static_cast<double>(x)) != static_cast<double>(x))
                    ++bad;
            CHECK(bad == 0);
        }
    }
    SECTION("a long noise region between voice stays rigid; the voice after it aligns")
    {
        std::vector<Syl> syls = {Syl{0.0, 0.0, 0.05, 0.25, 220.0}, Syl{0.0, 0.0, 0.40, 0.25, 220.0},
                                 Syl{0.05, 0.0, 0.05, 0.25, 220.0}};
        const Pair p = makePair(sr, syls, ms({0, 15, -10}));
        const Result r = align(p, 25);
        checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "noise_region", 5.0);
    }
}

TEST_CASE("dtw_low_high_f0", "[align]")
{
    const double sr = 48000.0;
    for (double f0 : {100.0, 350.0})
    {
        std::vector<Syl> syls(8, Syl{0.0, 0.0, 0.04, 0.12, f0});
        const Pair p = makePair(sr, syls, ms({0, 20, -10, -20, 10, 20, -20, 0}));
        const Result r = align(p, 30);
        checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "f0_" + std::to_string(static_cast<int>(f0)), 5.0);
    }
}

TEST_CASE("dtw_breath_in_dub", "[align]")
{
    // The dub breathes before the second phrase where the guide is silent; the breath is translated
    // rigidly and the voice after it still aligns (the dub's onset is 20 ms early).
    const double sr = 48000.0;
    const std::vector<Syl> gs = {Syl{0.0, 0.0, 0.05, 0.30, 220.0}, Syl{0.35, 0.0, 0.0, 0.30, 220.0}};
    const std::vector<Syl> ds = {Syl{0.0, 0.0, 0.05, 0.30, 220.0}, Syl{0.12, 0.15, 0.0, 0.30, 220.0}};
    const Pair p{build(sr, 0.3, gs), build(sr, 0.3, ds)};
    REQUIRE(std::any_of(p.dub.segs.begin(), p.dub.segs.end(), [](const Segment& s) { return s.cls == SegmentClass::Breath; }));
    const Result r = align(p, 25);
    checkMonotonic(r.map);
    checkSlopes(r.map, p.dub.segs);
    checkRigid(r.map, p.dub.segs);
    checkOnsets(r, p, "breath", 5.0);
    // Phrase 1's release: its vowel absorbs the 20 ms (silence and breath are rigid), so the release
    // lands 20 ms late. Within the tolerance here only because the offset change across the gap (20 ms)
    // is <= tolerance; the general bound is 2 x tolerance (dtw_multi_phrase_release).
    checkReleases(r.map, p, gs, "breath", 25.0);
}

TEST_CASE("dtw_non_identical_dub", "[align]")
{
    // A different take: own consonant noise, F1/F2 10-15 % off, f0 1-3 st up, level 3-6 dB off.
    for (double sr : {44100.0, 48000.0})
    {
        DYNAMIC_SECTION("smooth +/-40 ms warp, sr " << sr)
        {
            const auto syls = guideAttack(phrase());
            const auto other = otherSinger(syls);
            const Pair p = makePair(sr, syls, smoothWarp(sr, syls), 0.3, &other);
            const Result r = align(p, 50);
            checkMonotonic(r.map);
            checkSlopes(r.map, p.dub.segs);
            checkRigid(r.map, p.dub.segs);
            checkOnsets(r, p, "other_known_warp", 5.0);
            checkCost(r.st, sr, "other_known_warp");
        }
        DYNAMIC_SECTION("fast rap, +/-30 ms jitter, sr " << sr)
        {
            const auto syls = guideAttack(std::vector<Syl>(10, Syl{0.0, 0.0, 0.035, 0.085, 220.0}));
            const auto other = otherSinger(syls);
            const Pair p = makePair(sr, syls, ms({0, 30, 0, -30, 0, 30, 15, -15, -30, 0}), 0.3, &other);
            const Result r = align(p, 40);
            checkMonotonic(r.map);
            checkSlopes(r.map, p.dub.segs);
            checkRigid(r.map, p.dub.segs);
            checkOnsets(r, p, "other_fast_rap", 5.0);
            checkCost(r.st, sr, "other_fast_rap");
        }
    }
}

TEST_CASE("dtw_multi_phrase_release", "[align]")
{
    // Three phrases of three syllables, 250 ms apart; the dub (a different take) moves each phrase as a
    // whole plus a few ms per syllable. Releases are logged against construction truth. Silence is rigid,
    // so a phrase-final vowel's release lands off by the change of offset across the following gap
    // (header: at most 2 x tolerance).
    const double sr = 48000.0;
    std::vector<Syl> syls;
    for (int ph = 0; ph < 3; ++ph)
        for (int k = 0; k < 3; ++k)
            syls.push_back(Syl{k == 0 && ph > 0 ? 0.25 : 0.03, 0.0, 0.05, 0.15, 220.0});
    syls = guideAttack(syls);
    const auto other = otherSinger(syls);
    SECTION("phrase offsets change by <= tolerance across each gap: releases within the tolerance")
    {
        // Phrases at about +10, -10, +12 ms (+/-5 ms per syllable): the offset changes across the gaps
        // (15 and 17 ms) are <= tolerance, which is the only condition under which |release| <= tol holds.
        const Pair p = makePair(sr, syls, ms({10, 15, 5, -10, -15, -5, 12, 17, 7}), 0.3, &other);
        const Result r = align(p, 25);
        checkMonotonic(r.map);
        checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "multi_phrase", 5.0);
        checkCost(r.st, sr, "multi_phrase");
        checkReleases(r.map, p, syls, "multi_phrase", 25.0);
    }
    SECTION("phrase offsets change by ~44 ms across a gap: releases within 2 x tolerance + slack")
    {
        // Phrases at about +22, -22 and 0 ms with uneven per-syllable jitter, so the global offset (the
        // voiced-overlap peak) sits near 0 and every phrase stays inside the tolerance of it, while the
        // offset changes across the gaps are 44 ms (> tolerance, < 2 x tolerance) and 22 ms. Slack 5 ms:
        // the snapped onset offsets carry the two takes' classifier onset-latency difference (measured up
        // to 2.5 ms on these fixtures), and the global offset is estimated on a 1 ms grid.
        const Pair p = makePair(sr, syls, ms({22, 20, 23, -21, -23, -20, 2, -3, 1}), 0.3, &other);
        const Result r = align(p, 25);
        checkMonotonic(r.map);
        checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "multi_phrase_large", 5.0);
        checkReleases(r.map, p, syls, "multi_phrase_large", 2.0 * 25.0 + 5.0);
    }
}

TEST_CASE("dtw_extra_and_missing_dub_syllable", "[align]")
{
    const double sr = 48000.0;
    const auto syls = guideAttack(std::vector<Syl>(8, Syl{0.06, 0.0, 0.05, 0.20, 220.0}));
    const auto deltas = ms({0, 10, -10, 5, 0, -5, 10, 0});
    SECTION("the dub sings an extra syllable the guide does not have")
    {
        // A short syllable in the dub only, ending 50 ms before syllable 5's consonant; the guide is
        // silent there (a silent placeholder keeps the syllable indices aligned).
        auto g = syls;
        g[4] = Syl{0.05, 0.0, 0.04, 0.08, 220.0, 0, 1.0, 0.0, 0.005};
        g[4].silent = true;
        g[5].gap = 0.05;
        auto d = otherSinger(g);
        d[4].silent = false;
        const Pair p = makePair(sr, g, deltas, 0.3, &d);
        REQUIRE(p.dub.onsets[4] >= 0);
        const Result r = align(p, 25);
        checkMonotonic(r.map);
        checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "extra_syllable", 5.0); // syllable 4 has no guide counterpart: skipped
        checkCost(r.st, sr, "extra_syllable");
    }
    SECTION("the dub leaves out a syllable the guide has")
    {
        auto d = otherSinger(syls);
        d[4].silent = true;
        const Pair p = makePair(sr, syls, deltas, 0.3, &d);
        const Result r = align(p, 25);
        checkMonotonic(r.map);
        checkSlopes(r.map, p.dub.segs);
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "missing_syllable", 5.0);
        checkCost(r.st, sr, "missing_syllable");
    }
}

TEST_CASE("dtw_edge_mid_vowel", "[align]")
{
    // A region cut mid-word: the dub starts and ends inside a vowel (no silence at either end), and the
    // first and last onsets need offsets of opposite sign. The map stays strictly monotonic and inside
    // the slope limits at both edges.
    const double sr = 48000.0;
    for (double edgeVowel : {0.03, 0.05, 0.10})
    {
        std::vector<Syl> syls(6, Syl{0.04, 0.0, 0.05, 0.20, 220.0});
        syls.front() = Syl{0.0, 0.0, 0.0, edgeVowel, 220.0};
        syls.back().vowel = edgeVowel;
        syls = guideAttack(syls);
        syls.front().attack = 0.0; // the region starts mid-vowel
        const auto other = otherSinger(syls);
        // amp 45 / tolerance 50: the edge runs' two end offsets can be ~45 ms apart over < 80 ms of
        // vowel (no interior knots), which only the edge slope clamp keeps monotonic.
        for (const auto [amp, tol] : {std::pair<double, int>{25.0, 25}, std::pair<double, int>{45.0, 50}})
            for (double s : {1.0, -1.0})
        {
            if (edgeVowel + 0.001 * amp * s < 0.02)
                continue; // the dub's first vowel would vanish
            const auto deltas = ms({0, amp * s, 10 * s, -10 * s, -20 * s, -amp * s});
            const Pair p = makePair(sr, syls, deltas, 0.0, &other, 0.0);
            CAPTURE(edgeVowel, amp, s);
            const Result r = align(p, tol);
            checkMonotonic(r.map);
            checkSlopes(r.map, p.dub.segs);
            checkRigid(r.map, p.dub.segs);
        }
    }
}
