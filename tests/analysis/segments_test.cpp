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

    // With a track that also covers the label context (what a caller wanting sub-range determinism
    // passes), the reads still stay inside the same margin.
    {
        const auto ctx = static_cast<int64_t>(std::ceil(hvda::kSegmentContextSec * sr));
        const auto wide = hvda::trackPitch(x, len, sr, cfg, off, r0 - ctx, r1 + ctx);
        lo = std::numeric_limits<int64_t>::max();
        hi = std::numeric_limits<int64_t>::min();
        const auto segsWide = hvda::classifySegments(fetch, len, sr, wide, off, r0, r1);
        checkWellFormed(segsWide, off + r0, off + r1);
        metric("subrange touched span (context track)", sr, static_cast<double>(hi - lo));
        CHECK(lo >= r0 - margin);
        CHECK(hi <= r1 + margin);
    }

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

namespace
{
/// A phrase with every class and several class changes: silence, vowel, fry, vowel, sibilant, vowel,
/// breath, vowel, short burst, vowel, silence.
AudioBuffer richPhrase(double sr)
{
    const double breathRms = std::pow(10.0, -45.0 / 20.0);
    return sig::concat({sig::silence(0.25, sr), sig::vowel(220.0, kFormants, 0.4, sr),
                        sig::pulses(45.0, 0.3, sr, {0.5}, 10.0), sig::vowel(220.0, kFormants, 0.3, sr),
                        sig::noiseBurst(0.15, sr, 0.3, 3u, 4000.0), sig::vowel(220.0, kFormants, 0.3, sr),
                        scaledTo(sig::noiseBurst(0.25, sr, 0.5, 9u), breathRms), sig::vowel(180.0, kFormants, 0.35, sr),
                        sig::noiseBurst(0.015, sr, 0.3, 5u, 2000.0), sig::vowel(180.0, kFormants, 0.3, sr),
                        sig::silence(0.25, sr)});
}

std::vector<Segment> clipTo(const std::vector<Segment>& segs, int64_t lo, int64_t hi)
{
    std::vector<Segment> out;
    for (const auto& g : segs)
        if (g.end > lo && g.start < hi)
            out.push_back({std::max(g.start, lo), std::min(g.end, hi), g.cls, g.confidence});
    return out;
}

bool sameLabels(const std::vector<Segment>& a, const std::vector<Segment>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].start != b[i].start || a[i].end != b[i].end || a[i].cls != b[i].cls)
            return false;
    return true;
}
} // namespace

TEST_CASE("segments_subrange_matches_full", "[segments]")
{
    // Sub-range determinism (design #16): classifying [r0, r1) gives exactly the full-file result
    // clipped to [r0, r1), with no edge margin, wherever the range edges fall (inside vowels, fry,
    // sibilant, breath, silence). The track only has to cover the range plus kSegmentContextSec.
    for (double sr : kRates)
    {
        const auto buf = richPhrase(sr);
        const float* x = buf.data[0].data();
        const size_t n = buf.frames();
        const auto fullTrack = hvda::trackPitch(x, n, sr);
        const auto full = hvda::classifySegments(x, n, sr, fullTrack);
        dump("subrange_matches_full full", sr, full);
        checkWellFormed(full, 0, static_cast<int64_t>(n));
        const auto ctx = static_cast<int64_t>(std::ceil(hvda::kSegmentContextSec * sr));
        for (double len : {0.25, 0.6})
            for (double t0 = 0.013; t0 + len < static_cast<double>(n) / sr; t0 += 0.0617)
            {
                const int64_t r0 = at(t0, sr), r1 = at(t0 + len, sr);
                const auto track = hvda::trackPitch(x, n, sr, {}, 0, std::max<int64_t>(0, r0 - ctx),
                                                    std::min<int64_t>(static_cast<int64_t>(n), r1 + ctx));
                const auto sub = hvda::classifySegments(x, n, sr, track, 0, r0, r1);
                const auto want = clipTo(full, r0, r1);
                CAPTURE(sr, t0, len, describe(sub, sr), describe(want, sr));
                checkWellFormed(sub, r0, r1);
                CHECK(sameLabels(sub, want));
            }
    }
}

TEST_CASE("segments_fry_robust", "[segments]")
{
    // Real fry is irregular, shimmery, formant-filtered and often breathy; whatever the pulse test makes
    // of it, a fry run between two voiced stretches must never be Unvoiced or Breath (design #1: creak
    // is shifted with its note).
    struct Variant
    {
        const char* label;
        sig::FryOptions opt;
    };
    std::vector<Variant> variants;
    for (uint32_t seed : {1u, 2u, 3u, 4u, 5u})
        for (double peak : {0.05, 0.15, 0.4})
        {
            sig::FryOptions raw; // bare impulses, mild jitter
            raw.formantFiltered = false;
            raw.jitterPct = 10.0;
            raw.seed = seed;
            // Bare one-sample impulses carry little energy: at peak 0.05 and 96 kHz every 10 ms window
            // is below the -55 dBFS activity threshold (Silence by definition), so raw starts at 0.1.
            raw.peak = 2.0 * peak;
            variants.push_back({"raw", raw});
            sig::FryOptions shimmery; // formant-filtered, irregular, strong shimmer
            shimmery.jitterPct = 30.0;
            shimmery.shimmerPct = 50.0;
            shimmery.seed = seed;
            shimmery.peak = peak;
            variants.push_back({"shimmery", shimmery});
            sig::FryOptions breathy; // very irregular spacing, slow mean rate, aspiration noise
            breathy.meanHz = 35.0;
            breathy.jitterPct = 45.0;
            breathy.shimmerPct = 40.0;
            breathy.aspirationDb = -12.0;
            breathy.seed = seed;
            breathy.peak = peak;
            variants.push_back({"breathy", breathy});
            sig::FryOptions fast; // irregular fry near the top of the fry range
            fast.meanHz = 55.0;
            fast.jitterPct = 35.0;
            fast.shimmerPct = 30.0;
            fast.aspirationDb = -18.0;
            fast.seed = seed;
            fast.peak = peak;
            variants.push_back({"fast", fast});
        }
    for (double sr : kRates)
        for (const auto& v : variants)
        {
            const auto buf = sig::concat({sig::vowel(220.0, kFormants, 0.4, sr), sig::fry(0.3, sr, v.opt),
                                          sig::vowel(220.0, kFormants, 0.4, sr)});
            const auto segs = classify(buf);
            CAPTURE(sr, v.label, v.opt.seed, v.opt.peak, describe(segs, sr));
            checkWellFormed(segs, 0, static_cast<int64_t>(buf.frames()));
            CHECK(allIn(segs, sr, 0.0, 1.1, [](SegmentClass c) {
                return c == SegmentClass::Creak || c == SegmentClass::Voiced;
            }));
        }
}

TEST_CASE("segments_fricative_between_vowels_unvoiced", "[segments]")
{
    // The fry fallback must not swallow genuine fricatives: an "s" (noise above 4 kHz, 20 ms ramps)
    // between two vowels stays Unvoiced at several levels and noise seeds.
    for (double sr : kRates)
        for (uint32_t seed : {21u, 22u, 23u})
            for (double amp : {0.1, 0.3})
            {
                auto s = sig::noiseBurst(0.14, sr, amp, seed, 4000.0);
                const auto ramp = at(0.020, sr);
                const auto len = static_cast<int64_t>(s.frames());
                for (int64_t i = 0; i < ramp; ++i)
                {
                    const auto g = static_cast<float>(static_cast<double>(i) / static_cast<double>(ramp));
                    s.data[0][static_cast<size_t>(i)] *= g;
                    s.data[0][static_cast<size_t>(len - 1 - i)] *= g;
                }
                const auto buf = sig::concat({sig::vowel(220.0, kFormants, 0.4, sr), s, sig::vowel(220.0, kFormants, 0.4, sr)});
                const auto segs = classify(buf);
                CAPTURE(sr, seed, amp, describe(segs, sr));
                checkWellFormed(segs, 0, static_cast<int64_t>(buf.frames()));
                CHECK(allIn(segs, sr, 0.425, 0.515, [](SegmentClass c) { return c == SegmentClass::Unvoiced; }));
                CHECK(allIn(segs, sr, 0.0, 0.94, [](SegmentClass c) { return c != SegmentClass::Creak; }));
            }
}

TEST_CASE("segments_jitter_stays_voiced", "[segments]")
{
    // A steady vowel with 2-3 % period jitter (rough / expressive voice) is one note: >= 95 % of its
    // steady part Voiced (or Creak), nothing Unvoiced, Breath or Silence (an Unvoiced hole would leave a
    // stretch of the note unshifted, design #1).
    constexpr double kPad = 0.2, kSec = 1.0, kEdge = 0.05;
    for (double sr : kRates)
        for (double f0 : {110.0, 150.0, 220.0, 330.0})
            for (double jitter : {2.0, 3.0})
                for (uint32_t seed : {1u, 2u, 3u})
                {
                    const auto buf = sig::concat({sig::silence(kPad, sr), sig::vowel(f0, kFormants, kSec, sr, jitter, seed),
                                                  sig::silence(kPad, sr)});
                    const auto segs = classify(buf);
                    checkWellFormed(segs, 0, static_cast<int64_t>(buf.frames()));
                    const int64_t a = at(kPad + kEdge, sr), b = at(kPad + kSec - kEdge, sr);
                    int64_t shifted = 0;
                    for (const auto& g : segs)
                    {
                        const int64_t lo = std::max(g.start, a), hi = std::min(g.end, b);
                        if (hi > lo && (g.cls == SegmentClass::Voiced || g.cls == SegmentClass::Creak))
                            shifted += hi - lo;
                    }
                    const double frac = static_cast<double>(shifted) / static_cast<double>(b - a);
                    metric("jitter f=" + std::to_string(int(f0)) + " j=" + std::to_string(int(jitter)) + " seed=" +
                               std::to_string(seed) + " shiftedFrac",
                           sr, frac);
                    CAPTURE(sr, f0, jitter, seed, frac, describe(segs, sr));
                    CHECK(frac >= 0.95);
                    CHECK(allIn(segs, sr, kPad + kEdge, kPad + kSec - kEdge, [](SegmentClass c) {
                        return c == SegmentClass::Voiced || c == SegmentClass::Creak;
                    }));
                }
}
