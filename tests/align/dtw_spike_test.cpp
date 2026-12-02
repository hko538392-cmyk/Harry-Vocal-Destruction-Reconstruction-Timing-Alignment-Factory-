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
struct Syl
{
    double gap = 0.0, breath = 0.0, cons = 0.0, vowel = 0.15, f0 = 220.0;
};

struct Take
{
    AudioBuffer buf;
    std::vector<int64_t> onsets; ///< exact vowel start samples (construction truth)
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

/// Consonants, breaths and vowel colours depend only on the syllable index, so the guide and the dub
/// share their content and differ only in timing.
Take build(double sr, double lead, const std::vector<Syl>& syls, double tail = 0.3)
{
    Take t;
    t.buf = sig::silence(lead, sr);
    auto append = [&](const AudioBuffer& p) { t.buf = sig::concat({t.buf, p}); };
    for (size_t i = 0; i < syls.size(); ++i)
    {
        const Syl& s = syls[i];
        if (s.gap > 0.0)
            append(sig::silence(s.gap, sr));
        if (s.breath > 0.0)
        {
            append(scaledTo(sig::noiseBurst(s.breath, sr, 0.5, 100u + static_cast<uint32_t>(i)), std::pow(10.0, -45.0 / 20.0)));
            append(sig::silence(0.06, sr));
        }
        if (s.cons > 0.0)
            append(sig::noiseBurst(s.cons, sr, 0.3, 1u + static_cast<uint32_t>(i), 4000.0));
        t.onsets.push_back(static_cast<int64_t>(t.buf.frames()));
        append(sig::vowel(s.f0, kVowels[i % kVowels.size()], s.vowel, sr));
    }
    append(sig::silence(tail, sr));
    const float* x = t.buf.data[0].data();
    const auto track = hvda::trackPitch(x, t.buf.frames(), sr);
    t.segs = hvda::classifySegments(x, t.buf.frames(), sr, track);
    return t;
}

/// The dub: same syllables with vowel onsets moved by deltas[i] seconds. Consonants and gaps keep their
/// length; the vowel before each onset absorbs the change (a rigid-consonant time warp).
std::vector<Syl> warped(const std::vector<Syl>& syls, const std::vector<double>& deltas, double& lead)
{
    std::vector<Syl> d = syls;
    lead += deltas[0];
    for (size_t i = 0; i + 1 < d.size(); ++i)
        d[i].vowel += deltas[i + 1] - deltas[i];
    return d;
}

struct Pair
{
    Take guide, dub;
};

Pair makePair(double sr, const std::vector<Syl>& syls, const std::vector<double>& deltas, double lead = 0.3)
{
    double dubLead = lead;
    const auto dubSyls = warped(syls, deltas, dubLead);
    return {build(sr, lead, syls), build(sr, dubLead, dubSyls)};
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
        if (i == skip)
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
        checkRigid(r.map, p.dub.segs);
        checkOnsets(r, p, "fast_rap", 5.0);
        checkCost(r.st, sr, "fast_rap");
    }
}

TEST_CASE("dtw_noise_only_no_warp", "[align]")
{
    const double sr = 48000.0;
    SECTION("noise-only takes: a pure translation (no voiced content to warp)")
    {
        Pair p;
        for (Take* t : {&p.guide, &p.dub})
        {
            t->buf = sig::concat({sig::silence(0.3, sr), sig::noiseBurst(1.0, sr, 0.3, t == &p.guide ? 11u : 12u, 4000.0),
                                  sig::silence(0.3, sr)});
            const auto track = hvda::trackPitch(t->buf.data[0].data(), t->buf.frames(), sr);
            t->segs = hvda::classifySegments(t->buf.data[0].data(), t->buf.frames(), sr, track);
        }
        const Result r = align(p, 25);
        CHECK(r.st.globalOffset == 0);
        for (const auto& k : r.map.srcToOut)
            CHECK(k.second - k.first == 0);
    }
    SECTION("a long noise region between voice stays rigid; the voice after it aligns")
    {
        std::vector<Syl> syls = {Syl{0.0, 0.0, 0.05, 0.25, 220.0}, Syl{0.0, 0.0, 0.40, 0.25, 220.0},
                                 Syl{0.05, 0.0, 0.05, 0.25, 220.0}};
        const Pair p = makePair(sr, syls, ms({0, 15, -10}));
        const Result r = align(p, 25);
        checkMonotonic(r.map);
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
    checkRigid(r.map, p.dub.segs);
    checkOnsets(r, p, "breath", 5.0);
}
