#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/analysis/PitchTrack.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace sig = hvda::signals;
using hvda::AudioBuffer;
using hvda::PitchFrame;
using hvda::PitchTrack;

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr std::array<double, 3> kFormants = {700.0, 1200.0, 2600.0};
constexpr std::array<double, 3> kRates = {44100.0, 48000.0, 96000.0};

PitchTrack track(const AudioBuffer& b) { return hvda::trackPitch(b.data[0].data(), b.frames(), b.sampleRate); }

double cents(double hz, double ref) { return 1200.0 * std::log2(hz / ref); }

double median(std::vector<double> v)
{
    if (v.empty())
        return 1e9;
    std::sort(v.begin(), v.end());
    const size_t m = v.size() / 2;
    return v.size() % 2 ? v[m] : 0.5 * (v[m - 1] + v[m]);
}

/// Set HVDA_PRINT_METRICS=1 to log measured values (used for the task report).
void metric(const std::string& name, double sr, double value)
{
    if (std::getenv("HVDA_PRINT_METRICS"))
        std::printf("METRIC %-40s sr=%-6.0f %.4f\n", name.c_str(), sr, value);
}

using Truth = std::function<double(double /*seconds*/)>;

struct Stats
{
    double voicedFrac = 0;
    double medianAbsCents = 1e9;
    double medianSignedCents = 1e9;
    double gpeFrac = 1; ///< voiced frames with |error| > 50 c
    int octaveJumps = 0; ///< consecutive voiced frames more than 600 c apart
};

Stats statsAgainst(const PitchTrack& t, const Truth& truth)
{
    Stats s;
    if (t.frames.empty())
        return s;
    std::vector<double> absErr, signedErr;
    int voiced = 0, gross = 0;
    const PitchFrame* prev = nullptr;
    for (const auto& f : t.frames)
    {
        if (!f.voiced)
        {
            prev = nullptr;
            continue;
        }
        ++voiced;
        const double e = cents(f.hz, truth(static_cast<double>(f.samplePos) / t.sampleRate));
        absErr.push_back(std::fabs(e));
        signedErr.push_back(e);
        if (std::fabs(e) > 50.0)
            ++gross;
        if (prev && std::fabs(cents(f.hz, prev->hz)) > 600.0)
            ++s.octaveJumps;
        prev = &f;
    }
    s.voicedFrac = static_cast<double>(voiced) / static_cast<double>(t.frames.size());
    s.medianAbsCents = median(absErr);
    s.medianSignedCents = median(signedErr);
    s.gpeFrac = voiced ? static_cast<double>(gross) / voiced : 1.0;
    return s;
}

Truth constant(double hz)
{
    return [hz](double) { return hz; };
}

AudioBuffer scaledToPeakDb(AudioBuffer b, double dbfs)
{
    float peak = 0.0f;
    for (float s : b.data[0])
        peak = std::max(peak, std::fabs(s));
    const float g = static_cast<float>(std::pow(10.0, dbfs / 20.0)) / peak;
    for (float& s : b.data[0])
        s *= g;
    return b;
}

double unvoicedFrac(const PitchTrack& t)
{
    size_t u = 0;
    for (const auto& f : t.frames)
        u += f.voiced ? 0 : 1;
    return t.frames.empty() ? 0.0 : static_cast<double>(u) / static_cast<double>(t.frames.size());
}
} // namespace

TEST_CASE("tracker_vowel_accuracy", "[pitch]")
{
    for (double sr : kRates)
        for (double f : {82.0, 110.0, 220.0, 440.0, 880.0})
        {
            const auto t = track(sig::vowel(f, kFormants, 2.0, sr));
            const auto s = statsAgainst(t, constant(f));
            metric("vowel_accuracy f=" + std::to_string(int(f)) + " medAbsCents", sr, s.medianAbsCents);
            metric("vowel_accuracy f=" + std::to_string(int(f)) + " voicedFrac", sr, s.voicedFrac);
            CAPTURE(sr, f, s.medianAbsCents, s.voicedFrac);
            CHECK(s.medianAbsCents < 5.0);
            CHECK(s.voicedFrac >= 0.95);
        }
}

TEST_CASE("tracker_octave_robust", "[pitch]")
{
    for (double sr : kRates)
    {
        const std::pair<AudioBuffer, double> cases[] = {{sig::vowel(110.0, kFormants, 2.0, sr), 110.0},
                                                        {sig::harmonics(150.0, 2, 8, 2.0, sr), 150.0}};
        for (const auto& [buf, f] : cases)
        {
            const auto s = statsAgainst(track(buf), constant(f));
            metric("octave_robust f=" + std::to_string(int(f)) + " gpeFrac", sr, s.gpeFrac);
            metric("octave_robust f=" + std::to_string(int(f)) + " octaveJumps", sr, s.octaveJumps);
            metric("octave_robust f=" + std::to_string(int(f)) + " voicedFrac", sr, s.voicedFrac);
            CAPTURE(sr, f, s.gpeFrac, s.octaveJumps, s.voicedFrac);
            CHECK(s.gpeFrac < 0.01);
            CHECK(s.octaveJumps == 0);
            CHECK(s.voicedFrac >= 0.95);
        }
    }
}

TEST_CASE("tracker_period_doubling", "[pitch]")
{
    for (double sr : kRates)
    {
        const auto t = track(sig::pulses(200.0, 2.0, sr, {1.0, 0.6}));
        REQUIRE(!t.frames.empty());
        int at200OrUnsure = 0, confident100 = 0;
        for (const auto& f : t.frames)
        {
            const bool near200 = f.hz > 0 && std::fabs(cents(f.hz, 200.0)) < 50.0;
            const bool near100 = f.hz > 0 && std::fabs(cents(f.hz, 100.0)) < 50.0;
            if (near200 || f.confidence < 0.5f)
                ++at200OrUnsure;
            if (near100 && f.confidence >= 0.5f)
                ++confident100;
        }
        metric("period_doubling 200Hz-or-conf<0.5 frac", sr,
               static_cast<double>(at200OrUnsure) / static_cast<double>(t.frames.size()));
        metric("period_doubling confident100 count", sr, confident100);
        CAPTURE(sr, at200OrUnsure, t.frames.size(), confident100);
        CHECK(at200OrUnsure == static_cast<int>(t.frames.size()));
        CHECK(confident100 == 0);
    }
}

TEST_CASE("tracker_vibrato_follows", "[pitch]")
{
    for (double sr : kRates)
    {
        const double f0 = 330.0, depth = 50.0, rate = 5.5;
        const auto t = track(sig::vibrato(f0, depth, rate, 2.0, sr));
        // Generator: instantaneous f(t) = f0 * 2^(depth * sin(2 pi rate t) / 1200).
        std::vector<double> got, want;
        for (const auto& f : t.frames)
            if (f.voiced)
            {
                const double sec = static_cast<double>(f.samplePos) / sr;
                got.push_back(cents(f.hz, f0));
                want.push_back(depth * std::sin(2.0 * kPi * rate * sec));
            }
        REQUIRE(got.size() > 10);
        double mg = 0, mw = 0;
        for (size_t i = 0; i < got.size(); ++i)
        {
            mg += got[i];
            mw += want[i];
        }
        mg /= static_cast<double>(got.size());
        mw /= static_cast<double>(got.size());
        double sgw = 0, sgg = 0, sww = 0;
        for (size_t i = 0; i < got.size(); ++i)
        {
            sgw += (got[i] - mg) * (want[i] - mw);
            sgg += (got[i] - mg) * (got[i] - mg);
            sww += (want[i] - mw) * (want[i] - mw);
        }
        const double corr = sgw / std::sqrt(sgg * sww);
        const double voicedFrac = static_cast<double>(got.size()) / static_cast<double>(t.frames.size());
        metric("vibrato_follows correlation", sr, corr);
        metric("vibrato_follows voicedFrac", sr, voicedFrac);
        CAPTURE(sr, corr, voicedFrac);
        CHECK(corr > 0.95);
        CHECK(voicedFrac >= 0.95);
    }
}

TEST_CASE("tracker_glide_monotonic", "[pitch]")
{
    for (double sr : kRates)
    {
        const auto t = track(sig::glide(220.0, 440.0, 2.0, sr));
        int pairs = 0, rising = 0;
        for (size_t i = 1; i < t.frames.size(); ++i)
            if (t.frames[i].voiced && t.frames[i - 1].voiced)
            {
                ++pairs;
                rising += t.frames[i].hz > t.frames[i - 1].hz ? 1 : 0;
            }
        const double frac = pairs ? static_cast<double>(rising) / pairs : 0.0;
        metric("glide_monotonic positiveDeltaFrac", sr, frac);
        metric("glide_monotonic voicedPairs", sr, pairs);
        CAPTURE(sr, pairs, rising, frac);
        CHECK(pairs >= static_cast<int>(0.9 * static_cast<double>(t.frames.size())));
        CHECK(frac >= 0.95);
    }
}

TEST_CASE("tracker_noise_unvoiced", "[pitch]")
{
    for (double sr : kRates)
        for (double hp : {0.0, 4000.0})
        {
            const auto t = track(sig::noiseBurst(2.0, sr, 0.3, 7u, hp));
            const double u = unvoicedFrac(t);
            metric("noise_unvoiced hp=" + std::to_string(int(hp)) + " unvoicedFrac", sr, u);
            CAPTURE(sr, hp, u);
            REQUIRE(!t.frames.empty());
            CHECK(u >= 0.90);
        }
}

TEST_CASE("tracker_silence_no_nan", "[pitch]")
{
    for (double sr : kRates)
    {
        const auto t = track(sig::silence(5.0, sr));
        REQUIRE(!t.frames.empty());
        bool allUnvoiced = true, allFinite = true;
        for (const auto& f : t.frames)
        {
            allUnvoiced = allUnvoiced && !f.voiced;
            allFinite = allFinite && std::isfinite(f.hz) && std::isfinite(f.confidence);
        }
        CAPTURE(sr);
        CHECK(allUnvoiced);
        CHECK(allFinite);
    }
}

TEST_CASE("tracker_level_independent", "[pitch]")
{
    for (double sr : kRates)
    {
        const auto base = sig::vowel(220.0, kFormants, 2.0, sr);
        const auto quiet = statsAgainst(track(scaledToPeakDb(base, -40.0)), constant(220.0));
        const auto loud = statsAgainst(track(scaledToPeakDb(base, -6.0)), constant(220.0));
        const double diff = std::fabs(quiet.medianSignedCents - loud.medianSignedCents);
        metric("level_independent medianDiffCents", sr, diff);
        metric("level_independent -40dB medAbsCents", sr, quiet.medianAbsCents);
        metric("level_independent -40dB voicedFrac", sr, quiet.voicedFrac);
        CAPTURE(sr, quiet.medianSignedCents, loud.medianSignedCents, quiet.voicedFrac, loud.voicedFrac);
        CHECK(diff < 1.0);
        CHECK(quiet.medianAbsCents < 5.0);
        CHECK(loud.medianAbsCents < 5.0);
        CHECK(quiet.voicedFrac >= 0.95);
        CHECK(loud.voicedFrac >= 0.95);
    }
}

TEST_CASE("tracker_dc_rumble", "[pitch]")
{
    for (double sr : kRates)
    {
        const auto buf = sig::withDcAndRumble(sig::vowel(220.0, kFormants, 2.0, sr), 0.2, 25.0, -12.0);
        const auto s = statsAgainst(track(buf), constant(220.0));
        metric("dc_rumble medAbsCents", sr, s.medianAbsCents);
        metric("dc_rumble voicedFrac", sr, s.voicedFrac);
        CAPTURE(sr, s.medianAbsCents, s.voicedFrac);
        CHECK(s.medianAbsCents < 5.0);
        CHECK(s.voicedFrac >= 0.95);
    }
}

TEST_CASE("tracker_subrange_consistent", "[pitch]")
{
    for (double sr : kRates)
    {
        // 13 s: voiced/unvoiced/vibrato/glide material; the [10, 12] s range spans a glide -> vowel join.
        const auto buf = sig::concat({sig::vowel(147.0, kFormants, 3.0, sr), sig::noiseBurst(1.0, sr, 0.3, 3u),
                                      sig::vibrato(330.0, 50.0, 5.5, 4.0, sr), sig::glide(200.0, 300.0, 3.0, sr),
                                      sig::vowel(220.0, kFormants, 2.0, sr)});
        const float* x = buf.data[0].data();
        const size_t n = buf.frames();
        const auto whole = hvda::trackPitch(x, n, sr);
        REQUIRE(whole.hop > 0);
        const int64_t hop = whole.hop;
        const auto snap = [&](double sec) { return (static_cast<int64_t>(std::llround(sec * sr)) / hop) * hop; };
        const int64_t r0 = snap(10.0), r1 = snap(12.0);
        // Pass a pointer starting at 9 s (startSample on the hop grid) so the call also exercises
        // startSample; the analysed range is [10, 12) s in source samples.
        const int64_t off = snap(9.0);
        const auto sub = hvda::trackPitch(x + off, n - static_cast<size_t>(off), sr, {}, off, r0 - off, r1 - off);

        REQUIRE(sub.hop == whole.hop);
        REQUIRE(!sub.frames.empty());
        CHECK(sub.frames.front().samplePos == r0);
        CHECK(static_cast<int64_t>(sub.frames.size()) == (r1 - r0 + hop - 1) / hop);

        const int64_t c0 = static_cast<int64_t>(std::llround(10.2 * sr));
        const int64_t c1 = static_cast<int64_t>(std::llround(11.8 * sr));
        int compared = 0, mismatched = 0;
        for (const auto& f : sub.frames)
        {
            if (f.samplePos < c0 || f.samplePos > c1)
                continue;
            REQUIRE(f.samplePos % hop == 0);
            const auto& w = whole.frames.at(static_cast<size_t>(f.samplePos / hop));
            REQUIRE(w.samplePos == f.samplePos);
            ++compared;
            if (w.voiced != f.voiced || w.hz != f.hz || w.confidence != f.confidence)
                ++mismatched;
        }
        metric("subrange_consistent mismatched", sr, mismatched);
        CAPTURE(sr, compared, mismatched);
        CHECK(compared > 0);
        CHECK(mismatched == 0);
    }
}

TEST_CASE("tracker_rejects_off_grid_start", "[pitch]")
{
    const auto buf = sig::vowel(220.0, kFormants, 0.5, 48000.0);
    CHECK_THROWS_AS(hvda::trackPitch(buf.data[0].data(), buf.frames(), 48000.0, {}, 1), std::invalid_argument);
}

TEST_CASE("tracker_hzAt", "[pitch]")
{
    PitchTrack t;
    t.sampleRate = 48000.0;
    t.hop = 240;
    t.frames = {{0, 200.0f, 1.0f, true}, {240, 400.0f, 1.0f, true}, {480, 300.0f, 0.2f, false}};
    CHECK(std::fabs(t.hzAt(0) - 200.0f) < 1e-3f);
    CHECK(std::fabs(t.hzAt(120) - 200.0f * std::sqrt(2.0f)) < 1e-2f); // geometric midpoint
    CHECK(std::fabs(t.hzAt(300) - 400.0f) < 1e-3f);                   // nearer frame voiced
    CHECK(t.hzAt(420) == 0.0f);                                        // nearer frame unvoiced
    CHECK(t.hzAt(10000) == 0.0f);                                      // clamps to last (unvoiced)
    CHECK(std::fabs(t.hzAt(-50) - 200.0f) < 1e-3f);                    // clamps to first
    CHECK(PitchTrack{}.hzAt(0) == 0.0f);
}

TEST_CASE("pitch_jitter_no_octave_errors", "[pitch]")
{
    // Rough / expressive voices reach 2-3 % period jitter (uniform per-period deviation of up to that
    // much). In the steady part of a jittered vowel: >= 95 % of frames voiced, no voiced frame more than
    // 300 cents from the nominal f0 (octave errors make the pitch marks skip periods), and the median
    // error against the true f0 small. The true f0 of a jittered voice at a frame is its local mean pulse
    // rate: the ground-truth pulses inside the tracker's analysis window (2 / minHz = 50 ms around the
    // frame centre). Against the nominal f0 the median error is dominated by how far the window's
    // random periods average away from it (~8 c at 110 Hz, 2 %), which no tracker can remove.
    constexpr double kPad = 0.2, kSec = 1.0, kEdge = 0.05, kHalfWindow = 0.025;
    for (double sr : kRates)
        for (double f0 : {110.0, 150.0, 220.0, 330.0})
            for (double jitter : {2.0, 3.0})
                for (uint32_t seed : {1u, 2u, 3u})
                {
                    const auto buf = sig::concat({sig::silence(kPad, sr), sig::vowel(f0, kFormants, kSec, sr, jitter, seed),
                                                  sig::silence(kPad, sr)});
                    const auto pulses = sig::vowelPulsePositions(f0, kSec, sr, jitter, seed);
                    const auto t = track(buf);
                    const double pad = std::llround(kPad * sr);
                    int frames = 0, voiced = 0, gross = 0;
                    double worst = 0.0;
                    std::vector<double> absErr;
                    for (const auto& f : t.frames)
                    {
                        const double c = static_cast<double>(f.samplePos) - pad; // within the vowel
                        if (c < kEdge * sr || c > (kSec - kEdge) * sr)
                            continue;
                        ++frames;
                        if (!f.voiced)
                            continue;
                        ++voiced;
                        const double nominal = std::fabs(cents(f.hz, f0));
                        worst = std::max(worst, nominal);
                        gross += nominal > 300.0 ? 1 : 0;
                        double first = -1.0, last = -1.0;
                        int count = 0;
                        for (double p : pulses)
                            if (std::fabs(p - c) <= kHalfWindow * sr)
                            {
                                if (count++ == 0)
                                    first = p;
                                last = p;
                            }
                        REQUIRE(count >= 2);
                        const double localHz = sr * (count - 1) / (last - first);
                        absErr.push_back(std::fabs(cents(f.hz, localHz)));
                    }
                    const double voicedFrac = frames ? static_cast<double>(voiced) / frames : 0.0;
                    const double med = median(absErr);
                    const std::string label = "jitter f=" + std::to_string(int(f0)) + " j=" + std::to_string(int(jitter)) +
                                              " seed=" + std::to_string(seed);
                    metric(label + " voicedFrac", sr, voicedFrac);
                    metric(label + " medAbsCents(local)", sr, med);
                    metric(label + " worstCents(nominal)", sr, worst);
                    CAPTURE(sr, f0, jitter, seed, frames, voiced, gross, worst, med);
                    REQUIRE(frames > 100);
                    CHECK(voicedFrac >= 0.95);
                    CHECK(gross == 0);
                    CHECK(med < (jitter < 2.5 ? 5.0 : 10.0));
                }
}
