#include <catch2/catch_test_macros.hpp>

#include <hvda/align/Sync.h>

#include "Phrase.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace hvda;
using namespace hvda::signals;

namespace
{
constexpr double kSr = 24000.0; // synthetic tests run at a lower rate: the maths is rate independent
constexpr double kSec = 20.0;

struct Pair
{
    std::vector<Syllable> leadSyl, folSyl;
    AudioBuffer lead, fol;
};

Pair makePair(double offsetSec, double stretch = 1.0, double jitterSec = 0.0, double gain = 1.0, double noise = 0.0,
              double f0Scale = 1.0, double sec = kSec)
{
    Pair p;
    p.leadSyl = leadPhrase(sec);
    p.folSyl = takeOf(p.leadSyl, offsetSec, stretch, jitterSec, f0Scale);
    p.lead = renderPhrase(p.leadSyl, sec, kSr);
    p.fol = renderPhrase(p.folSyl, sec + 2.0, kSr, gain, noise);
    return p;
}

/// Onset errors (ms) after applying `map` to the follower's known onsets.
std::vector<double> onsetErrorsMs(const Pair& p, const TimeMap& map)
{
    std::vector<double> e;
    for (size_t i = 0; i < p.leadSyl.size(); ++i)
    {
        const double xf = p.folSyl[i].onset * kSr;
        if (xf < 0.0 || xf >= static_cast<double>(p.fol.frames()))
            continue;
        const double out = map.srcToOut.empty() ? xf : map.outAtExact(xf);
        e.push_back((out - p.leadSyl[i].onset * kSr) / kSr * 1000.0);
    }
    return e;
}

double maxAbs(const std::vector<double>& v)
{
    double m = 0.0;
    for (double x : v)
        m = std::max(m, std::fabs(x));
    return m;
}

double p90Abs(std::vector<double> v)
{
    for (double& x : v)
        x = std::fabs(x);
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[static_cast<size_t>(0.9 * static_cast<double>(v.size() - 1))];
}
} // namespace

TEST_CASE("estimateOffset recovers a pure shift", "[sync]")
{
    for (double off : {0.35, -0.8, 1.9})
    {
        const Pair p = makePair(off);
        const auto r = estimateOffset(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
        INFO("off " << off << " reason " << r.reason);
        REQUIRE(r.ok);
        // lead = follower + offsetSamples; the follower is `off` later than the lead
        CHECK(std::fabs(r.offsetSamples / kSr + off) < 0.004);
        CHECK(r.confidence > 0.3);
    }
}

TEST_CASE("estimateOffset survives level and noise differences", "[sync]")
{
    const Pair p = makePair(0.5, 1.0, 0.0, 0.35, 0.02, 1.02);
    const auto r = estimateOffset(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    REQUIRE(r.ok);
    CHECK(std::fabs(r.offsetSamples / kSr + 0.5) < 0.006);
}

TEST_CASE("estimateOffset refuses silence, noise and too-short input", "[sync][hostile]")
{
    const Pair p = makePair(0.2);
    const AudioBuffer sil = silence(10.0, kSr);
    auto r = estimateOffset(p.lead.data[0].data(), p.lead.frames(), sil.data[0].data(), sil.frames(), kSr);
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.reason.empty());
    const AudioBuffer nz = noiseBurst(10.0, kSr, 0.3, 11u);
    r = estimateOffset(p.lead.data[0].data(), p.lead.frames(), nz.data[0].data(), nz.frames(), kSr);
    CHECK_FALSE(r.ok); // unrelated material
    const AudioBuffer tiny = silence(0.01, kSr);
    r = estimateOffset(p.lead.data[0].data(), p.lead.frames(), tiny.data[0].data(), tiny.frames(), kSr);
    CHECK_FALSE(r.ok);
    r = estimateOffset(nullptr, 0, nullptr, 0, kSr);
    CHECK_FALSE(r.ok);
}

TEST_CASE("alignToLead removes a constant offset to within a few ms", "[sync]")
{
    const Pair p = makePair(0.42);
    const SyncResult r = alignToLead(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    INFO(r.reason);
    REQUIRE(r.ok);
    REQUIRE_FALSE(r.alreadyInTime);
    const auto e = onsetErrorsMs(p, r.map);
    CHECK(maxAbs(e) < 12.0);
    CHECK(p90Abs(e) < 8.0);
    CHECK(p90Abs(onsetErrorsMs(p, TimeMap{})) > 300.0); // it was really 420 ms out
}

TEST_CASE("alignToLead removes drift (1.5 percent stretch)", "[sync]")
{
    const Pair p = makePair(0.25, 1.015); // 300 ms of drift over 20 s
    const SyncResult r = alignToLead(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    INFO(r.reason);
    REQUIRE(r.ok);
    const auto e = onsetErrorsMs(p, r.map);
    CHECK(maxAbs(e) < 25.0);
    CHECK(p90Abs(e) < 12.0);
    // monotone
    for (size_t i = 1; i < r.map.srcToOut.size(); ++i)
    {
        CHECK(r.map.srcToOut[i].first >= r.map.srcToOut[i - 1].first);
        CHECK(r.map.srcToOut[i].second >= r.map.srcToOut[i - 1].second);
    }
}

TEST_CASE("alignToLead copes with level, noise and detune", "[sync]")
{
    const Pair p = makePair(-0.31, 1.008, 0.0, 0.3, 0.03, 1.03);
    const SyncResult r = alignToLead(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    INFO(r.reason);
    REQUIRE(r.ok);
    CHECK(p90Abs(onsetErrorsMs(p, r.map)) < 15.0);
}

TEST_CASE("alignToLead leaves a vocal that is already in time alone", "[sync]")
{
    const Pair p = makePair(0.0, 1.0, 0.0, 0.7, 0.01, 1.0);
    const SyncResult r = alignToLead(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    INFO(r.reason);
    REQUIRE(r.ok);
    CHECK(r.alreadyInTime);
    CHECK(r.map.srcToOut.empty());
}

TEST_CASE("alignToLead is deterministic across repeated runs", "[sync]")
{
    const Pair p = makePair(0.4, 1.01);
    const auto a = alignToLead(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    const auto b = alignToLead(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    REQUIRE(a.ok);
    REQUIRE(b.ok);
    CHECK(a.map.srcToOut == b.map.srcToOut);
    CHECK(a.coarseOffsetSamples == b.coarseOffsetSamples);
}

TEST_CASE("alignToLead hostile inputs fail with a reason", "[sync][hostile]")
{
    const Pair p = makePair(0.2);
    const AudioBuffer sil = silence(8.0, kSr);
    auto r = alignToLead(p.lead.data[0].data(), p.lead.frames(), sil.data[0].data(), sil.frames(), kSr);
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.reason.empty());
    // very short capture (0.5 s of the follower)
    const size_t shortN = static_cast<size_t>(0.5 * kSr);
    r = alignToLead(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), shortN, kSr);
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.reason.empty());
    r = alignToLead(nullptr, 0, nullptr, 0, kSr);
    CHECK_FALSE(r.ok);
    // clipped follower still aligns (or fails readably), never crashes
    AudioBuffer clip = p.fol;
    for (auto& s : clip.data[0])
        s = std::clamp(s * 12.0f, -1.0f, 1.0f);
    r = alignToLead(p.lead.data[0].data(), p.lead.frames(), clip.data[0].data(), clip.frames(), kSr);
    if (r.ok)
        CHECK(p90Abs(onsetErrorsMs(p, r.map)) < 25.0);
    else
        CHECK_FALSE(r.reason.empty());
}

TEST_CASE("takes that never sound at the same time are told apart from takes that differ", "[sync][hostile]")
{
    // Same phrase, but the lead only sounds in the first 8 s and the follower only after 12 s: there is
    // nothing to compare, and the message must say that rather than "not the same performance".
    Pair p = makePair(0.0);
    std::fill(p.lead.data[0].begin() + static_cast<long>(8.0 * kSr), p.lead.data[0].end(), 0.0f);
    std::fill(p.fol.data[0].begin(), p.fol.data[0].begin() + static_cast<long>(12.0 * kSr), 0.0f);
    const auto r = alignToLead(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    CHECK_FALSE(r.ok);
    CHECK(r.reason.find("same time") != std::string::npos);
    const auto e = estimateOffset(p.lead.data[0].data(), p.lead.frames(), p.fol.data[0].data(), p.fol.frames(), kSr);
    CHECK_FALSE(e.ok);
    CHECK(e.reason.find("same time") != std::string::npos);
}

TEST_CASE("blendWarp: tightness and feel", "[sync][blend]")
{
    // a map with a 200 ms offset plus a +/- 30 ms wobble (period ~ 0.5 s): the "natural drift"
    TimeMap full;
    const double sr = 24000.0;
    for (int64_t x = 0; x <= static_cast<int64_t>(20 * sr); x += 480)
    {
        const double t = static_cast<double>(x) / sr;
        const double d = 0.2 + 0.03 * std::sin(2.0 * 3.14159265358979 * t / 0.5);
        full.srcToOut.emplace_back(x, x + static_cast<int64_t>(d * sr));
    }
    const auto shiftAt = [&](const TimeMap& m, double t) { return (m.outAtExact(t * sr) - t * sr) / sr; };

    const TimeMap off = blendWarp(full, 0.0, 0.0, sr);
    for (double t : {2.0, 7.3, 15.1})
        CHECK(std::fabs(shiftAt(off, t)) < 1.0e-4);

    const TimeMap tight = blendWarp(full, 1.0, 0.0, sr);
    for (double t : {2.0, 7.3, 15.1})
        CHECK(std::fabs(shiftAt(tight, t) - shiftAt(full, t)) < 0.0015);

    const TimeMap loose = blendWarp(full, 1.0, 1.0, sr);
    double minS = 1e9, maxS = -1e9;
    for (double t = 4.0; t < 16.0; t += 0.01)
    {
        minS = std::min(minS, shiftAt(loose, t));
        maxS = std::max(maxS, shiftAt(loose, t));
    }
    CHECK(maxS - minS < 0.006);          // the wobble is not removed from the map...
    CHECK(std::fabs(shiftAt(loose, 9.0) - 0.2) < 0.01); // ...but the offset is

    const TimeMap half = blendWarp(full, 0.5, 0.0, sr);
    CHECK(std::fabs(shiftAt(half, 9.0) - 0.5 * shiftAt(full, 9.0)) < 0.002);

    for (const TimeMap* m : {&off, &tight, &loose, &half})
        for (size_t i = 1; i < m->srcToOut.size(); ++i)
        {
            REQUIRE(m->srcToOut[i].first >= m->srcToOut[i - 1].first);
            REQUIRE(m->srcToOut[i].second >= m->srcToOut[i - 1].second);
        }
    CHECK(blendWarp(TimeMap{}, 1.0, 0.0, sr).srcToOut.empty());
}

TEST_CASE("taperEnds: the shift fades to nothing where the section meets unshifted audio", "[sync][blend]")
{
    const double sr = 24000.0;
    const int64_t a = static_cast<int64_t>(2.0 * sr), b = static_cast<int64_t>(8.0 * sr);
    TimeMap full; // a constant 40 ms shift
    for (int64_t x = 0; x <= static_cast<int64_t>(10 * sr); x += 480)
        full.srcToOut.emplace_back(x, x + static_cast<int64_t>(0.04 * sr));
    const auto shiftAt = [&](const TimeMap& m, double t) { return (m.outAtExact(t * sr) - t * sr) / sr; };

    const TimeMap both = taperEnds(full, a, b, sr, true, true);
    CHECK(std::fabs(shiftAt(both, 2.0)) < 1.0e-3);          // no shift at either edge: both copies coincide
    CHECK(std::fabs(shiftAt(both, 8.0)) < 1.0e-3);
    CHECK(shiftAt(both, 2.125) > 0.01);                      // and it comes in smoothly
    CHECK(shiftAt(both, 2.125) < 0.03);
    CHECK(std::fabs(shiftAt(both, 5.0) - 0.04) < 1.0e-3);   // the middle is untouched
    // an edge that is the start / end of the audio keeps its shift
    const TimeMap hiOnly = taperEnds(full, a, b, sr, false, true);
    CHECK(std::fabs(shiftAt(hiOnly, 2.0) - 0.04) < 1.0e-3);
    CHECK(std::fabs(shiftAt(hiOnly, 8.0)) < 1.0e-3);
    const TimeMap none = taperEnds(full, a, b, sr, false, false);
    CHECK(std::fabs(shiftAt(none, 2.0) - 0.04) < 1.0e-3);
    CHECK(std::fabs(shiftAt(none, 8.0) - 0.04) < 1.0e-3);
    // a big shift gets a longer, gentler taper: the stretch stays modest
    TimeMap big;
    for (int64_t x = 0; x <= static_cast<int64_t>(10 * sr); x += 480)
        big.srcToOut.emplace_back(x, x + static_cast<int64_t>(0.3 * sr));
    const TimeMap bt = taperEnds(big, a, b, sr, true, true);
    double maxSlope = 0.0;
    for (size_t i = 1; i < bt.srcToOut.size(); ++i)
    {
        REQUIRE(bt.srcToOut[i].second >= bt.srcToOut[i - 1].second);
        const double dx = static_cast<double>(bt.srcToOut[i].first - bt.srcToOut[i - 1].first);
        if (dx > 0)
            maxSlope = std::max(maxSlope, static_cast<double>(bt.srcToOut[i].second - bt.srcToOut[i - 1].second) / dx);
    }
    CHECK(maxSlope < 1.6);
    CHECK(std::fabs(shiftAt(bt, 2.0)) < 1.0e-3);
    // a section shorter than two tapers still works and stays monotone
    const TimeMap tiny = taperEnds(full, a, a + 6000, sr, true, true);
    for (size_t i = 1; i < tiny.srcToOut.size(); ++i)
        REQUIRE(tiny.srcToOut[i].second >= tiny.srcToOut[i - 1].second);
    CHECK(taperEnds(TimeMap{}, a, b, sr, true, true).srcToOut.empty());
}
