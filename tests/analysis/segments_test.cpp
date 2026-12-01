#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace sig = hvda::signals;
using hvda::AudioBuffer;
using hvda::Segment;
using hvda::SegmentClass;

namespace
{
constexpr std::array<double, 3> kFormants = {700.0, 1200.0, 2600.0};
constexpr std::array<double, 3> kRates = {44100.0, 48000.0, 96000.0};

const char* name(SegmentClass c)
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

std::string describe(const std::vector<Segment>& segs, double sr)
{
    std::string s;
    char line[128];
    for (const auto& g : segs)
    {
        std::snprintf(line, sizeof line, "[%.4f, %.4f) %s %.2f\n", static_cast<double>(g.start) / sr,
                      static_cast<double>(g.end) / sr, name(g.cls), static_cast<double>(g.confidence));
        s += line;
    }
    return s;
}

/// Set HVDA_PRINT_METRICS=1 to log measured values (used for the task report).
void metric(const std::string& label, double sr, double value)
{
    if (std::getenv("HVDA_PRINT_METRICS"))
        std::printf("METRIC %-44s sr=%-6.0f %.4f\n", label.c_str(), sr, value);
}

void dump(const std::string& label, double sr, const std::vector<Segment>& segs)
{
    if (std::getenv("HVDA_PRINT_METRICS"))
        std::printf("SEGMENTS %s sr=%.0f\n%s", label.c_str(), sr, describe(segs, sr).c_str());
}

/// Contiguous, non-empty, exactly covering [lo, hi), confidences in [0, 1].
void checkWellFormed(const std::vector<Segment>& segs, int64_t lo, int64_t hi)
{
    REQUIRE(!segs.empty());
    CHECK(segs.front().start == lo);
    CHECK(segs.back().end == hi);
    for (size_t i = 0; i < segs.size(); ++i)
    {
        CHECK(segs[i].end > segs[i].start);
        CHECK(segs[i].confidence >= 0.0f);
        CHECK(segs[i].confidence <= 1.0f);
        if (i > 0)
        {
            CHECK(segs[i].start == segs[i - 1].end);
            CHECK(segs[i].cls != segs[i - 1].cls); // adjacent equal classes are merged
        }
    }
}

std::vector<Segment> classify(const AudioBuffer& b)
{
    const float* x = b.data[0].data();
    const auto track = hvda::trackPitch(x, b.frames(), b.sampleRate);
    return hvda::classifySegments(x, b.frames(), b.sampleRate, track);
}

int64_t at(double sec, double sr) { return static_cast<int64_t>(std::llround(sec * sr)); }

/// True when every segment overlapping [t0, t1) seconds has an allowed class.
template <class Pred>
bool allIn(const std::vector<Segment>& segs, double sr, double t0, double t1, Pred ok)
{
    for (const auto& g : segs)
        if (g.end > at(t0, sr) && g.start < at(t1, sr) && !ok(g.cls))
            return false;
    return true;
}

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

double rmsOf(const AudioBuffer& b)
{
    double e = 0.0;
    for (float s : b.data[0])
        e += static_cast<double>(s) * s;
    return std::sqrt(e / static_cast<double>(b.frames()));
}
} // namespace

TEST_CASE("segments_basic_sequence", "[segments]")
{
    for (double sr : kRates)
    {
        const auto buf = sig::basicSequence(sr);
        const auto segs = classify(buf);
        dump("basic_sequence", sr, segs);
        CAPTURE(sr, describe(segs, sr));
        checkWellFormed(segs, 0, static_cast<int64_t>(buf.frames()));
        REQUIRE(segs.size() == 5);
        const SegmentClass want[5] = {SegmentClass::Silence, SegmentClass::Voiced, SegmentClass::Unvoiced,
                                      SegmentClass::Voiced, SegmentClass::Silence};
        for (size_t i = 0; i < 5; ++i)
            CHECK(segs[i].cls == want[i]);
        const double truth[4] = {0.30, 0.80, 0.95, 1.45};
        for (size_t i = 0; i < 4; ++i)
        {
            const double errMs = 1000.0 * static_cast<double>(segs[i].end - at(truth[i], sr)) / sr;
            metric("basic_sequence boundary " + std::to_string(i) + " err ms", sr, errMs);
            CAPTURE(i, errMs);
            CHECK(std::fabs(errMs) <= 10.0);
        }
    }
}

TEST_CASE("segments_breath", "[segments]")
{
    for (double sr : kRates)
    {
        const double rms = std::pow(10.0, -45.0 / 20.0); // -45 dBFS broadband (white) noise
        const auto buf = sig::concat({sig::vowel(220.0, kFormants, 0.4, sr),
                                      scaledTo(sig::noiseBurst(0.3, sr, 0.5, 7u), rms),
                                      sig::vowel(220.0, kFormants, 0.4, sr)});
        const auto segs = classify(buf);
        dump("breath", sr, segs);
        CAPTURE(sr, describe(segs, sr));
        checkWellFormed(segs, 0, static_cast<int64_t>(buf.frames()));
        CHECK(allIn(segs, sr, 0.42, 0.68, [](SegmentClass c) { return c == SegmentClass::Breath; }));
    }
}

TEST_CASE("segments_fry_in_note", "[segments]")
{
    for (double sr : kRates)
    {
        const auto buf = sig::concat({sig::vowel(220.0, kFormants, 0.4, sr), sig::pulses(45.0, 0.3, sr, {0.5}, 10.0),
                                      sig::vowel(220.0, kFormants, 0.4, sr)});
        const auto segs = classify(buf);
        dump("fry_in_note", sr, segs);
        CAPTURE(sr, describe(segs, sr));
        checkWellFormed(segs, 0, static_cast<int64_t>(buf.frames()));
        CHECK(allIn(segs, sr, 0.42, 0.68,
                    [](SegmentClass c) { return c == SegmentClass::Creak || c == SegmentClass::Voiced; }));
        CHECK(allIn(segs, sr, 0.0, 1.1, [](SegmentClass c) { return c != SegmentClass::Unvoiced; }));
    }
}

TEST_CASE("segments_voiced_fricative", "[segments]")
{
    for (double sr : kRates)
    {
        auto v = sig::vowel(150.0, kFormants, 0.6, sr);
        const auto noise = scaledTo(sig::noiseBurst(0.6, sr, 0.5, 11u, 4000.0), rmsOf(v) * std::pow(10.0, -6.0 / 20.0));
        for (size_t i = 0; i < v.frames(); ++i)
            v.data[0][i] += noise.data[0][i];
        const auto buf = sig::concat({sig::silence(0.2, sr), v, sig::silence(0.2, sr)});
        const auto segs = classify(buf);
        dump("voiced_fricative", sr, segs);
        CAPTURE(sr, describe(segs, sr));
        checkWellFormed(segs, 0, static_cast<int64_t>(buf.frames()));
        CHECK(allIn(segs, sr, 0.22, 0.78, [](SegmentClass c) { return c == SegmentClass::Voiced; }));
    }
}

TEST_CASE("segments_short_burst_unshifted", "[segments]")
{
    // A 15 ms plosive-like burst inside a note: the tracker's 50 ms window bridges it, the classifier
    // must still keep every burst sample out of Voiced/Creak (design #1).
    for (double sr : kRates)
    {
        const auto buf = sig::concat({sig::vowel(220.0, kFormants, 0.4, sr), sig::noiseBurst(0.015, sr, 0.3, 5u, 2000.0),
                                      sig::vowel(220.0, kFormants, 0.4, sr)});
        const auto segs = classify(buf);
        dump("short_burst_unshifted", sr, segs);
        CAPTURE(sr, describe(segs, sr));
        checkWellFormed(segs, 0, static_cast<int64_t>(buf.frames()));
        CHECK(allIn(segs, sr, 0.400, 0.415, [](SegmentClass c) { return c == SegmentClass::Unvoiced; }));
    }
}

TEST_CASE("segments_subrange_only", "[segments]")
{
    const double sr = 48000.0;
    const size_t n = static_cast<size_t>(600.0 * sr); // 600 s source
    std::vector<float> src(n, 0.0f);
    const auto seq = sig::basicSequence(sr); // 1.75 s placed at 300 s
    const int64_t place = at(300.0, sr);
    std::copy(seq.data[0].begin(), seq.data[0].end(), src.begin() + place);

    const hvda::PitchTrackerConfig cfg;
    const int hop = static_cast<int>(std::lround(0.005 * sr));
    const auto snap = [&](double sec) { return (at(sec, sr) / hop) * hop; };
    // Pointer starts at 200 s (startSample on the hop grid) to exercise startSample too.
    const int64_t off = snap(200.0);
    const float* x = src.data() + off;
    const size_t len = n - static_cast<size_t>(off);
    const int64_t r0 = at(300.1, sr) - off, r1 = at(301.6, sr) - off; // local range, deliberately off-grid

    const auto track = hvda::trackPitch(x, len, sr, cfg, off, r0, r1);
    REQUIRE(track.hop == hop);

    int64_t lo = std::numeric_limits<int64_t>::max(), hi = std::numeric_limits<int64_t>::min();
    int64_t total = 0;
    const hvda::SampleFetch fetch = [&](int64_t i, size_t count, float* dst) {
        REQUIRE(i >= 0);
        REQUIRE(i + static_cast<int64_t>(count) <= static_cast<int64_t>(len));
        lo = std::min(lo, i);
        hi = std::max(hi, i + static_cast<int64_t>(count));
        total += static_cast<int64_t>(count);
        std::memcpy(dst, x + i, count * sizeof(float));
    };
    const auto segs = hvda::classifySegments(fetch, len, sr, track, off, r0, r1);
    CAPTURE(describe(segs, sr));
    dump("subrange_only", sr, segs);
    checkWellFormed(segs, off + r0, off + r1);

    const int64_t margin = static_cast<int64_t>(cfg.warmupHops) * hop + hop;
    metric("subrange touched span", sr, static_cast<double>(hi - lo));
    metric("subrange allowed span", sr, static_cast<double>((r1 - r0) + 2 * margin));
    metric("subrange total fetched", sr, static_cast<double>(total));
    REQUIRE(hi > lo);
    CHECK(lo >= r0 - margin);
    CHECK(hi <= r1 + margin);
    CHECK(hi - lo <= (r1 - r0) + 2 * margin);

    // Sanity: the range content is still recognised (vowel at 300.3 s, burst at 300.8 s).
    const auto clsAt = [&](double sec) {
        const int64_t p = at(sec, sr);
        for (const auto& g : segs)
            if (p >= g.start && p < g.end)
                return g.cls;
        return SegmentClass::Silence;
    };
    CHECK(clsAt(300.15) == SegmentClass::Silence);
    CHECK(clsAt(300.5) == SegmentClass::Voiced);
    CHECK(clsAt(300.87) == SegmentClass::Unvoiced);
    CHECK(clsAt(301.2) == SegmentClass::Voiced);
}

TEST_CASE("segments_empty_and_off_grid", "[segments]")
{
    const auto buf = sig::vowel(220.0, kFormants, 0.3, 48000.0);
    const float* x = buf.data[0].data();
    const auto track = hvda::trackPitch(x, buf.frames(), 48000.0);
    CHECK(hvda::classifySegments(x, buf.frames(), 48000.0, track, 0, 100, 100).empty());
    CHECK_THROWS_AS(hvda::classifySegments(x, buf.frames(), 48000.0, track, 7), std::invalid_argument);
}
