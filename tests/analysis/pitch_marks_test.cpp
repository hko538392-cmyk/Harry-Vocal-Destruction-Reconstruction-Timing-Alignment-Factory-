#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace sig = hvda::signals;
using hvda::AudioBuffer;
using hvda::PitchMarks;
using hvda::Segment;
using hvda::SegmentClass;

namespace
{
constexpr std::array<double, 3> kFormants = {700.0, 1200.0, 2600.0};
constexpr std::array<double, 3> kRates = {44100.0, 48000.0, 96000.0};
constexpr double kPad = 0.2; // seconds of silence around test material

/// Set HVDA_PRINT_METRICS=1 to log measured values (used for the task report).
void metric(const std::string& label, double sr, double value)
{
    if (std::getenv("HVDA_PRINT_METRICS"))
        std::printf("METRIC %-44s sr=%-6.0f %.4f\n", label.c_str(), sr, value);
}

struct Analysis
{
    std::vector<Segment> segs;
    PitchMarks pm;
};

Analysis analyse(const AudioBuffer& b)
{
    const float* x = b.data[0].data();
    const auto track = hvda::trackPitch(x, b.frames(), b.sampleRate);
    Analysis a;
    a.segs = hvda::classifySegments(x, b.frames(), b.sampleRate, track);
    a.pm = hvda::findPitchMarks(x, b.frames(), b.sampleRate, track, a.segs);
    return a;
}

AudioBuffer inverted(AudioBuffer b)
{
    for (float& s : b.data[0])
        s = -s;
    return b;
}

AudioBuffer padded(const AudioBuffer& b) { return sig::concat({sig::silence(kPad, b.sampleRate), b, sig::silence(kPad, b.sampleRate)}); }

int64_t padFrames(double sr) { return static_cast<int64_t>(std::llround(kPad * sr)); }

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

const Segment* segmentAt(const std::vector<Segment>& segs, int64_t pos)
{
    for (const auto& g : segs)
        if (pos >= g.start && pos < g.end)
            return &g;
    return nullptr;
}

void checkAscending(const PitchMarks& pm)
{
    for (size_t i = 1; i < pm.marks.size(); ++i)
        REQUIRE(pm.marks[i] > pm.marks[i - 1]);
}

size_t nearestIndex(const std::vector<double>& truth, double pos)
{
    const auto it = std::lower_bound(truth.begin(), truth.end(), pos);
    if (it == truth.begin())
        return 0;
    if (it == truth.end())
        return truth.size() - 1;
    const size_t hi = static_cast<size_t>(it - truth.begin());
    return (pos - truth[hi - 1] <= truth[hi] - pos) ? hi - 1 : hi;
}

/// Paired offsets (other - ref) of each ref mark to the nearest other mark; checks one-to-one pairing.
struct Shift
{
    double maxAbs = 0.0;
    double spread = 0.0; ///< max - min offset
    bool oneToOne = true;
};

Shift shiftBetween(const std::vector<int64_t>& ref, const std::vector<int64_t>& other)
{
    Shift s;
    if (ref.size() != other.size() || ref.empty())
    {
        s.oneToOne = false;
        return s;
    }
    double lo = 1e18, hi = -1e18;
    for (size_t i = 0; i < ref.size(); ++i)
    {
        const double d = static_cast<double>(other[i] - ref[i]);
        lo = std::min(lo, d);
        hi = std::max(hi, d);
        s.maxAbs = std::max(s.maxAbs, std::fabs(d));
    }
    s.spread = hi - lo;
    return s;
}
} // namespace

TEST_CASE("pitchmarks_interval_consistency", "[pitchmarks]")
{
    for (double sr : kRates)
    {
        const double f0 = 150.0, sec = 1.0, jitter = 1.0;
        const auto buf = padded(sig::vowel(f0, kFormants, sec, sr, jitter));
        auto truth = sig::vowelPulsePositions(f0, sec, sr, jitter);
        for (double& p : truth)
            p += static_cast<double>(padFrames(sr));
        const auto a = analyse(buf);
        CAPTURE(sr, a.pm.marks.size());
        checkAscending(a.pm);
        REQUIRE(a.pm.marks.size() >= 2);

        const double period = sr / f0;
        double se = 0.0;
        size_t count = 0, unpaired = 0;
        for (size_t k = 0; k + 1 < a.pm.marks.size(); ++k)
        {
            const size_t j = nearestIndex(truth, static_cast<double>(a.pm.marks[k]));
            const size_t j1 = nearestIndex(truth, static_cast<double>(a.pm.marks[k + 1]));
            if (j1 != j + 1)
            {
                ++unpaired; // skipped or doubled period
                continue;
            }
            const double e = static_cast<double>(a.pm.marks[k + 1] - a.pm.marks[k]) - (truth[j1] - truth[j]);
            se += e * e;
            ++count;
        }
        const double rmsPct = 100.0 * std::sqrt(se / static_cast<double>(std::max<size_t>(1, count))) / period;
        metric("interval_consistency rms % of period", sr, rmsPct);
        CAPTURE(rmsPct, unpaired, count);
        CHECK(unpaired == 0);
        CHECK(rmsPct < 1.0);

        // Coverage: every true pulse inside a shiftable segment (away from its edges) has a mark
        // within a quarter period.
        size_t inside = 0, marked = 0;
        for (double p : truth)
        {
            const auto pos = static_cast<int64_t>(std::llround(p));
            const Segment* g = segmentAt(a.segs, pos);
            if (!g || !shiftable(g->cls) || pos < g->start + static_cast<int64_t>(period) ||
                pos >= g->end - static_cast<int64_t>(period))
                continue;
            ++inside;
            const auto it = std::lower_bound(a.pm.marks.begin(), a.pm.marks.end(), pos - static_cast<int64_t>(period / 4));
            if (it != a.pm.marks.end() && static_cast<double>(*it) <= p + period / 4)
                ++marked;
        }
        CAPTURE(inside, marked);
        CHECK(inside > static_cast<size_t>(0.9 * sec * f0));
        CHECK(marked == inside);
    }
}

TEST_CASE("pitchmarks_glide_no_skip_or_double", "[pitchmarks]")
{
    for (double sr : kRates)
    {
        const double f0 = 150.0, f1 = 300.0, sec = 1.0;
        const auto buf = padded(sig::glide(f0, f1, sec, sr));
        const auto a = analyse(buf);
        CAPTURE(sr, a.pm.marks.size());
        checkAscending(a.pm);
        REQUIRE(a.pm.marks.size() >= 2);

        const double nGlide = std::llround(sec * sr);
        const auto localHz = [&](double pos) {
            const double t = std::clamp(pos - static_cast<double>(padFrames(sr)), 0.0, nGlide);
            return f0 * std::exp(std::log(f1 / f0) * t / nGlide);
        };
        double worst = 0.0;
        for (size_t k = 0; k + 1 < a.pm.marks.size(); ++k)
        {
            const double mid = 0.5 * static_cast<double>(a.pm.marks[k] + a.pm.marks[k + 1]);
            const double period = sr / localHz(mid);
            const double dev = std::fabs(static_cast<double>(a.pm.marks[k + 1] - a.pm.marks[k]) - period) / period;
            worst = std::max(worst, dev);
            CAPTURE(k, a.pm.marks[k], a.pm.marks[k + 1], period);
            CHECK(dev <= 0.15);
        }
        metric("glide worst interval deviation %", sr, 100.0 * worst);
        // The marks span (nearly) the whole glide.
        const double span = static_cast<double>(a.pm.marks.back() - a.pm.marks.front()) / sr;
        CAPTURE(span);
        CHECK(span >= 0.9 * sec);
    }
}

TEST_CASE("pitchmarks_polarity_invariant", "[pitchmarks]")
{
    for (double sr : kRates)
    {
        const double f0 = 150.0;
        const double period = sr / f0;
        const AudioBuffer cases[2] = {padded(sig::vowel(f0, kFormants, 1.0, sr, 1.0)), padded(sig::glide(150.0, 300.0, 1.0, sr))};
        for (int c = 0; c < 2; ++c)
        {
            const auto a = analyse(cases[c]);
            const auto b = analyse(inverted(cases[c]));
            const Shift s = shiftBetween(a.pm.marks, b.pm.marks);
            metric("polarity max shift (samples) case " + std::to_string(c), sr, s.maxAbs);
            CAPTURE(sr, c, a.pm.marks.size(), b.pm.marks.size(), s.maxAbs, s.spread);
            REQUIRE(s.oneToOne);
            // Either (near-)unchanged, or a constant offset across the phrase: never a per-period flip.
            CHECK((s.maxAbs < 0.1 * period || s.spread < 0.1 * period));
        }
    }
}

TEST_CASE("pitchmarks_only_in_shiftable_segments", "[pitchmarks]")
{
    for (double sr : kRates)
    {
        const auto buf = sig::basicSequence(sr);
        const auto a = analyse(buf);
        CAPTURE(sr, a.pm.marks.size());
        checkAscending(a.pm);
        for (int64_t m : a.pm.marks)
        {
            const Segment* g = segmentAt(a.segs, m);
            CAPTURE(m);
            REQUIRE(g != nullptr);
            CHECK(shiftable(g->cls));
        }
        // Both vowels (0.3-0.8 s and 0.95-1.45 s, 220 Hz) are marked.
        const auto countIn = [&](double t0, double t1) {
            return std::count_if(a.pm.marks.begin(), a.pm.marks.end(), [&](int64_t m) {
                return m >= std::llround(t0 * sr) && m < std::llround(t1 * sr);
            });
        };
        CHECK(countIn(0.32, 0.78) >= static_cast<long>(0.9 * 0.46 * 220.0));
        CHECK(countIn(0.97, 1.43) >= static_cast<long>(0.9 * 0.46 * 220.0));
        CHECK(countIn(0.0, 0.29) == 0);
        CHECK(countIn(1.46, 1.75) == 0);
    }
}

TEST_CASE("pitchmarks_creak_uses_own_pulses", "[pitchmarks]")
{
    for (double sr : kRates)
    {
        const double fryHz = 45.0, frySec = 0.3, jitter = 10.0, vowelSec = 0.4;
        const auto buf = sig::concat({sig::vowel(220.0, kFormants, vowelSec, sr), sig::pulses(fryHz, frySec, sr, {0.5}, jitter),
                                      sig::vowel(220.0, kFormants, vowelSec, sr)});
        auto truth = sig::pulsesPulsePositions(fryHz, frySec, sr, jitter);
        const double off = static_cast<double>(std::llround(vowelSec * sr));
        for (double& p : truth)
            p += off;
        const auto a = analyse(buf);
        CAPTURE(sr, a.pm.marks.size());
        checkAscending(a.pm);
        // Inside the fry (away from its edges), marks sit on the fry's own pulses, one each.
        const double lo = off + 0.02 * sr, hi = off + (frySec - 0.02) * sr;
        size_t pulsesInside = 0, hit = 0, marksInside = 0, offPulse = 0;
        for (double p : truth)
            if (p >= lo && p < hi)
            {
                ++pulsesInside;
                const auto it = std::lower_bound(a.pm.marks.begin(), a.pm.marks.end(), static_cast<int64_t>(p - 0.001 * sr));
                if (it != a.pm.marks.end() && static_cast<double>(*it) <= p + 0.001 * sr)
                    ++hit;
            }
        for (int64_t m : a.pm.marks)
            if (static_cast<double>(m) >= lo && static_cast<double>(m) < hi)
            {
                ++marksInside;
                const double p = truth[nearestIndex(truth, static_cast<double>(m))];
                if (std::fabs(static_cast<double>(m) - p) > 0.001 * sr)
                    ++offPulse;
            }
        CAPTURE(pulsesInside, hit, marksInside, offPulse);
        CHECK(pulsesInside >= 10);
        CHECK(hit == pulsesInside);
        CHECK(offPulse == 0);
    }
}

TEST_CASE("pitchmarks_deterministic", "[pitchmarks]")
{
    const double sr = 48000.0;
    const auto buf = sig::concat({sig::basicSequence(sr), padded(sig::glide(150.0, 300.0, 0.5, sr))});
    const auto a = analyse(buf);
    const auto b = analyse(buf);
    CHECK(!a.pm.marks.empty());
    CHECK(a.pm.marks == b.pm.marks);
    // Empty input and no shiftable segments: no marks.
    const PitchMarks none = hvda::findPitchMarks(nullptr, 0, sr, hvda::PitchTrack{}, {});
    CHECK(none.marks.empty());
    const auto quiet = sig::silence(0.5, sr);
    CHECK(analyse(quiet).pm.marks.empty());
}
