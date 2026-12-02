#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/Formant.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Maps.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace sig = hvda::signals;
using hvda::AudioBuffer;
using hvda::FormantCorrector;
using hvda::PitchMap;
using hvda::Segment;
using hvda::SegmentClass;

namespace
{
constexpr std::array<double, 3> kFormants = {700.0, 1200.0, 2600.0};
constexpr double kSr = 48000.0;
constexpr double kPad = 0.2;
constexpr double kPi = 3.14159265358979323846;

/// Set HVDA_PRINT_METRICS=1 to log measured values (used for the task report).
void metric(const std::string& label, double value)
{
    if (std::getenv("HVDA_PRINT_METRICS"))
        std::printf("METRIC %-52s %.4f\n", label.c_str(), value);
}

struct Analysis
{
    hvda::PitchTrack track;
    std::vector<Segment> segs;
    hvda::PitchMarks pm;
};

Analysis analyse(const AudioBuffer& b)
{
    const float* x = b.data[0].data();
    Analysis a;
    a.track = hvda::trackPitch(x, b.frames(), b.sampleRate);
    a.segs = hvda::classifySegments(x, b.frames(), b.sampleRate, a.track);
    a.pm = hvda::findPitchMarks(x, b.frames(), b.sampleRate, a.track, a.segs);
    return a;
}

PitchMap constCents(float c) { return PitchMap{{{0, c}}}; }

/// GrainEngine render with an identity TimeMap (the corrector's time-base precondition).
AudioBuffer grainShift(const AudioBuffer& in, const Analysis& a, const PitchMap& p)
{
    hvda::GrainEngine eng(in.sampleRate);
    AudioBuffer out;
    eng.process(in, a.pm, a.segs, p, hvda::TimeMap{}, out, 0, eng.outputLength(in, a.segs, p, hvda::TimeMap{}));
    return out;
}

/// GrainEngine shift followed by the corrector.
AudioBuffer shiftAndCorrect(const AudioBuffer& in, const Analysis& a, float cents, float formantCents)
{
    AudioBuffer out = grainShift(in, a, constCents(cents));
    FormantCorrector(in.sampleRate).apply(in, out, a.track, constCents(cents), a.segs, constCents(formantCents));
    return out;
}

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

// ---- LPC formant measurement --------------------------------------------------------------------

/// Autocorrelation LPC (Levinson-Durbin) of order p; returns a[0..p] with a[0] = 1.
std::vector<double> lpc(const std::vector<double>& x, int p)
{
    std::vector<double> r(static_cast<size_t>(p + 1), 0.0);
    for (int k = 0; k <= p; ++k)
        for (size_t i = static_cast<size_t>(k); i < x.size(); ++i)
            r[static_cast<size_t>(k)] += x[i] * x[i - static_cast<size_t>(k)];
    r[0] *= 1.0 + 1e-9; // tiny white-noise floor for numerical safety
    std::vector<double> a(static_cast<size_t>(p + 1), 0.0), tmp;
    a[0] = 1.0;
    double err = r[0];
    for (int i = 1; i <= p; ++i)
    {
        double acc = r[static_cast<size_t>(i)];
        for (int j = 1; j < i; ++j)
            acc += a[static_cast<size_t>(j)] * r[static_cast<size_t>(i - j)];
        const double k = -acc / err;
        tmp = a;
        for (int j = 1; j < i; ++j)
            a[static_cast<size_t>(j)] = tmp[static_cast<size_t>(j)] + k * tmp[static_cast<size_t>(i - j)];
        a[static_cast<size_t>(i)] = k;
        err *= 1.0 - k * k;
    }
    return a;
}

/// First two peaks (Hz) of the LPC envelope 1/|A| between 150 and 4000 Hz that lie within 30 dB of
/// its maximum there (2 Hz grid, parabolic refinement). {0, 0} when fewer than two peaks.
std::pair<double, double> lpcF1F2(const std::vector<double>& a, double sr)
{
    std::vector<double> f, db;
    for (double hz = 150.0; hz <= 4000.0; hz += 2.0)
    {
        const double w = 2.0 * kPi * hz / sr;
        double re = 0.0, im = 0.0;
        for (size_t k = 0; k < a.size(); ++k)
        {
            re += a[k] * std::cos(w * static_cast<double>(k));
            im -= a[k] * std::sin(w * static_cast<double>(k));
        }
        f.push_back(hz);
        db.push_back(-10.0 * std::log10(re * re + im * im + 1e-300));
    }
    const double mx = *std::max_element(db.begin(), db.end());
    std::vector<double> peaks;
    for (size_t i = 1; i + 1 < db.size() && peaks.size() < 2; ++i)
        if (db[i] > db[i - 1] && db[i] >= db[i + 1] && db[i] > mx - 30.0)
        {
            const double den = db[i - 1] - 2.0 * db[i] + db[i + 1];
            const double d = den < 0.0 ? 0.5 * (db[i - 1] - db[i + 1]) / den : 0.0;
            peaks.push_back(f[i] + 2.0 * d);
        }
    if (peaks.size() < 2)
        return {0.0, 0.0};
    return {peaks[0], peaks[1]};
}

/// F1/F2 by LPC (order 2 + sr / 1000, 30 ms Hamming frames every 10 ms), averaged over the frames of
/// channel 0 in [from, to) seconds.
std::pair<double, double> formants(const AudioBuffer& b, double from, double to)
{
    const double sr = b.sampleRate;
    const int order = 2 + static_cast<int>(std::lround(sr / 1000.0));
    const auto len = static_cast<size_t>(std::lround(0.030 * sr)), hop = static_cast<size_t>(std::lround(0.010 * sr));
    double s1 = 0.0, s2 = 0.0;
    int n = 0;
    std::vector<double> frame(len);
    for (auto s = static_cast<size_t>(from * sr); s + len <= static_cast<size_t>(to * sr); s += hop)
    {
        for (size_t i = 0; i < len; ++i)
            frame[i] = b.data[0][s + i] *
                       (0.54 - 0.46 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(len - 1)));
        const auto [f1, f2] = lpcF1F2(lpc(frame, order), sr);
        if (f1 <= 0.0)
            continue;
        s1 += f1;
        s2 += f2;
        ++n;
    }
    return n ? std::pair<double, double>{s1 / n, s2 / n} : std::pair<double, double>{0.0, 0.0};
}

/// Plain resampling pitch shift (formants move with the pitch): reads the input at `ratio` x speed
/// with linear interpolation. Output is shorter by 1 / ratio.
AudioBuffer resampleShift(const AudioBuffer& in, double ratio)
{
    AudioBuffer out = in;
    const auto& x = in.data[0];
    const auto n = static_cast<size_t>(static_cast<double>(x.size() - 1) / ratio);
    out.data[0].assign(n, 0.0f);
    for (size_t i = 0; i < n; ++i)
    {
        const double p = static_cast<double>(i) * ratio;
        const auto k = static_cast<size_t>(p);
        const double fr = p - static_cast<double>(k);
        out.data[0][i] = static_cast<float>((1.0 - fr) * x[k] + fr * x[k + 1]);
    }
    return out;
}

double relErr(double got, double want) { return std::abs(got / want - 1.0); }

double energy(const std::vector<float>& y, int64_t from, int64_t to)
{
    double e = 0.0;
    for (int64_t i = std::max<int64_t>(0, from); i < std::min<int64_t>(static_cast<int64_t>(y.size()), to); ++i)
        e += static_cast<double>(y[static_cast<size_t>(i)]) * y[static_cast<size_t>(i)];
    return e;
}

double db(double ratio) { return 10.0 * std::log10(ratio); }

/// Level change (dB) of `after` over `before` in every shiftable segment; returns the largest |dB|.
double maxSegmentLevelChangeDb(const std::vector<float>& before, const std::vector<float>& after,
                               const std::vector<Segment>& segs)
{
    double worst = 0.0;
    for (const auto& s : segs)
        if (shiftable(s.cls))
            worst = std::max(worst, std::abs(db(energy(after, s.start, s.end) / energy(before, s.start, s.end))));
    return worst;
}

/// Ground truth for "formants preserved at the new pitch": the same vowel synthesised directly at
/// `f0` with `fmts`, measured by the same estimator over its steady interior. LPC reads formants
/// through the harmonics, so at a high f0 its reading is pulled toward the nearest harmonic (a 700 Hz
/// F1 reads 635 Hz on vowel(300 Hz) and 598 Hz on vowel(600 Hz)); the ideal carries the same bias, so
/// comparing against it isolates the corrector's error. Comparing against the input's reading would
/// not: the ideal itself misses that by 10-15% at those pitches.
std::pair<double, double> idealFormants(double f0, std::array<double, 3> fmts, double sec)
{
    return formants(sig::vowel(f0, fmts, sec, kSr), 0.15, sec - 0.15);
}

std::array<double, 3> scaled(double k) { return {kFormants[0] * k, kFormants[1] * k, kFormants[2] * k}; }

/// Asserts F1/F2 of `out` over the steady interior of a vowel at [kPad, kPad + sec) are within 5% of
/// the ideal vowel at `targetF0` with `targetFmts`; returns the errors {F1, F2}.
std::pair<double, double> checkAgainstIdeal(const AudioBuffer& out, double sec, double targetF0,
                                            std::array<double, 3> targetFmts, const std::string& tag)
{
    const auto [i1, i2] = idealFormants(targetF0, targetFmts, sec);
    const auto [o1, o2] = formants(out, kPad + 0.15, kPad + sec - 0.15);
    metric(tag + " ideal F1 Hz", i1);
    metric(tag + " ideal F2 Hz", i2);
    metric(tag + " F1 Hz", o1);
    metric(tag + " F2 Hz", o2);
    metric(tag + " F1 err vs ideal", relErr(o1, i1));
    metric(tag + " F2 err vs ideal", relErr(o2, i2));
    CHECK(relErr(o1, i1) < 0.05);
    CHECK(relErr(o2, i2) < 0.05);
    return {relErr(o1, i1), relErr(o2, i2)};
}

AudioBuffer paddedVowel(double f0, double sec)
{
    return sig::concat({sig::silence(kPad, kSr), sig::vowel(f0, kFormants, sec, kSr), sig::silence(kPad, kSr)});
}

/// vowel(f0) shifted by `cents` through GrainEngine + corrector: F1/F2 within 5% of the ideal vowel at
/// the new pitch, and no shiftable segment's level changed by more than 1 dB by the correction.
void checkPreserved(double f0, double sec, float cents, const std::string& tag)
{
    const AudioBuffer in = paddedVowel(f0, sec);
    const Analysis a = analyse(in);
    const AudioBuffer psola = grainShift(in, a, constCents(cents));
    const AudioBuffer out = shiftAndCorrect(in, a, cents, 0.f);
    const double targetF0 = f0 * std::pow(2.0, cents / 1200.0);

    // Diagnostics for the report: the input's reading and the uncorrected PSOLA render's.
    const auto [r1, r2] = formants(in, kPad + 0.15, kPad + sec - 0.15);
    const auto [i1, i2] = idealFormants(targetF0, kFormants, sec);
    const auto [p1, p2] = formants(psola, kPad + 0.15, kPad + sec - 0.15);
    metric(tag + " input F1 Hz", r1);
    metric(tag + " input F2 Hz", r2);
    metric(tag + " psola-only F1 err vs ideal", relErr(p1, i1));
    metric(tag + " psola-only F2 err vs ideal", relErr(p2, i2));

    checkAgainstIdeal(out, sec, targetF0, kFormants, tag + " corrected");
    const double lvl = maxSegmentLevelChangeDb(psola.data[0], out.data[0], a.segs);
    metric(tag + " max segment level change dB", lvl);
    CHECK(lvl < 1.0);
}
} // namespace

TEST_CASE("formant_preserved_after_shift: vowel(200) +7 st keeps F1/F2 within 5%; resampling control > 10%",
          "[engine][formant]")
{
    checkPreserved(200.0, 0.8, 700.f, "f0=200 +7st");

    // Control: plain resampling by +7 st moves the formants with the pitch; the measurement sees it.
    const double ratio = std::pow(2.0, 7.0 / 12.0);
    const AudioBuffer rs = resampleShift(paddedVowel(200.0, 0.8), ratio);
    const auto [c1, c2] = formants(rs, (kPad + 0.15) / ratio, (kPad + 0.65) / ratio);
    const auto [i1, i2] = idealFormants(200.0 * ratio, kFormants, 0.8);
    metric("control resample +7st F1 err vs ideal", relErr(c1, i1));
    metric("control resample +7st F2 err vs ideal", relErr(c2, i2));
    CHECK(relErr(c1, i1) > 0.10);
    CHECK(relErr(c2, i2) > 0.10);
}

TEST_CASE("formant_low_high_f0: 90 Hz and 400 Hz vowels at +7 st keep F1/F2 within 5%", "[engine][formant]")
{
    checkPreserved(90.0, 0.8, 700.f, "f0=90 +7st");
    // 400 Hz -> 599 Hz: cepstral order 60 (original) and 40 (shifted), half the harmonic quefrency.
    checkPreserved(400.0, 0.8, 700.f, "f0=400 +7st");
}

TEST_CASE("formant_intentional_shift: formantSemis +200 c moves F1/F2 by 2^(2/12) within 5%", "[engine][formant]")
{
    const AudioBuffer in = paddedVowel(200.0, 0.8);
    const Analysis a = analyse(in);
    const double k = std::pow(2.0, 2.0 / 12.0);

    SECTION("pitch unchanged")
    {
        AudioBuffer out = in;
        FormantCorrector(kSr).apply(in, out, a.track, PitchMap{}, a.segs, constCents(200.f));
        checkAgainstIdeal(out, 0.8, 200.0, scaled(k), "formant +2st (pitch 0)");
    }
    SECTION("with a +7 st pitch shift")
    {
        // vowel(120) -> 180 Hz: at 300 Hz the estimator reads harmonics, not the moved formants (the
        // ideal vowel(300) with formants x 2^(2/12) reads F2 = 1922 Hz for a 1347 Hz resonance).
        const AudioBuffer low = paddedVowel(120.0, 0.8);
        const Analysis la = analyse(low);
        const AudioBuffer out = shiftAndCorrect(low, la, 700.f, 200.f);
        checkAgainstIdeal(out, 0.8, 120.0 * std::pow(2.0, 7.0 / 12.0), scaled(k), "formant +2st (f0 120, pitch +7st)");
    }
}

TEST_CASE("formant_unvoiced_untouched: Silence/Breath/Unvoiced samples stay bit-identical (#1)", "[engine][formant]")
{
    // vowel, fricative, vowel, breath, vowel: the corrector must change only Voiced/Creak samples.
    const AudioBuffer in = sig::concat({sig::silence(kPad, kSr), sig::vowel(220.0, kFormants, 0.4, kSr),
                                        sig::noiseBurst(0.12, kSr, 0.3, 1u, 4000.0), sig::vowel(220.0, kFormants, 0.4, kSr),
                                        sig::noiseBurst(0.2, kSr, 0.01, 7u, 300.0), sig::vowel(180.0, kFormants, 0.3, kSr),
                                        sig::silence(kPad, kSr)});
    const Analysis a = analyse(in);
    const AudioBuffer before = grainShift(in, a, constCents(700.f));
    AudioBuffer out = before;
    FormantCorrector(kSr).apply(in, out, a.track, constCents(700.f), a.segs, constCents(300.f));
    REQUIRE(out.frames() == before.frames());

    int rigid = 0, changedShiftable = 0;
    for (const auto& s : a.segs)
    {
        const size_t n = static_cast<size_t>(s.end - s.start);
        const bool same =
            std::memcmp(out.data[0].data() + s.start, before.data[0].data() + s.start, n * sizeof(float)) == 0;
        if (shiftable(s.cls))
            changedShiftable += same ? 0 : 1;
        else
        {
            ++rigid;
            CHECK(same);
        }
    }
    CHECK(rigid >= 3);
    CHECK(changedShiftable >= 3); // the corrector really ran
}

TEST_CASE("formant_guard_aperiodic_input: noise, fricative and breath input is left untouched", "[engine][formant]")
{
    const AudioBuffer inputs[] = {sig::noiseBurst(0.5, kSr, 0.3, 3u),         // white noise
                                  sig::noiseBurst(0.5, kSr, 0.2, 4u, 4000.0), // fricative
                                  sig::noiseBurst(0.5, kSr, 0.01, 5u, 300.0)}; // breath
    for (const auto& raw : inputs)
    {
        const AudioBuffer in = sig::concat({sig::silence(kPad, kSr), raw, sig::silence(kPad, kSr)});
        const Analysis a = analyse(in);
        AudioBuffer out = in;
        FormantCorrector(kSr).apply(in, out, a.track, constCents(700.f), a.segs, constCents(300.f));
        CHECK(out.data == in.data);
    }
}

TEST_CASE("formant_identity: zero shift and zero formant maps return the input exactly", "[engine][formant]")
{
    const AudioBuffer in = sig::basicSequence(kSr);
    const Analysis a = analyse(in);
    for (const PitchMap& zero : {PitchMap{}, constCents(0.f), PitchMap{{{0, 0.f}, {10000, 0.f}}}})
    {
        AudioBuffer out = in;
        FormantCorrector(kSr).apply(in, out, a.track, zero, a.segs, zero);
        CHECK(out.data == in.data);
    }
}

TEST_CASE("formant_time_base_checked: mismatched buffers are rejected", "[engine][formant]")
{
    const AudioBuffer in = sig::vowel(200.0, kFormants, 0.3, kSr);
    const Analysis a = analyse(in);
    AudioBuffer shorter = in;
    shorter.data[0].pop_back();
    CHECK_THROWS_AS(FormantCorrector(kSr).apply(in, shorter, a.track, constCents(700.f), a.segs, PitchMap{}),
                    std::invalid_argument);
    CHECK_THROWS_AS(FormantCorrector(kSr, 1000), std::invalid_argument);
}

TEST_CASE("formant_deterministic: repeated calls are bit-identical", "[engine][formant]")
{
    const AudioBuffer in = sig::basicSequence(kSr);
    const Analysis a = analyse(in);
    AudioBuffer x = grainShift(in, a, constCents(500.f)), y = x;
    FormantCorrector(kSr).apply(in, x, a.track, constCents(500.f), a.segs, constCents(-150.f));
    FormantCorrector(kSr).apply(in, y, a.track, constCents(500.f), a.segs, constCents(-150.f));
    CHECK(x.data == y.data);
}

TEST_CASE("formant_fast_rap_burst: a 60 ms syllable between noise at +7 st stays in place, level within 1 dB",
          "[engine][formant]")
{
    const AudioBuffer in = sig::concat({sig::silence(kPad, kSr), sig::noiseBurst(0.15, kSr, 0.2, 11u, 3000.0),
                                        sig::vowel(200.0, kFormants, 0.06, kSr), sig::noiseBurst(0.15, kSr, 0.2, 12u, 3000.0),
                                        sig::silence(kPad, kSr)});
    const Analysis a = analyse(in);
    const auto burst0 = static_cast<int64_t>(std::llround((kPad + 0.15) * kSr));
    const auto burst1 = burst0 + static_cast<int64_t>(std::llround(0.06 * kSr));
    const auto ms5 = static_cast<int64_t>(std::llround(0.005 * kSr));

    // The syllable's shiftable segment(s): those overlapping the true burst.
    int64_t seg0 = burst1, seg1 = burst0;
    for (const auto& s : a.segs)
        if (shiftable(s.cls) && s.end > burst0 && s.start < burst1)
        {
            seg0 = std::min(seg0, s.start);
            seg1 = std::max(seg1, s.end);
        }
    REQUIRE(seg0 < seg1);
    metric("burst segment start offset ms", 1000.0 * static_cast<double>(seg0 - burst0) / kSr);
    metric("burst segment end offset ms", 1000.0 * static_cast<double>(seg1 - burst1) / kSr);

    const AudioBuffer before = grainShift(in, a, constCents(700.f));
    const AudioBuffer out = shiftAndCorrect(in, a, 700.f, 0.f);
    std::vector<float> diff(out.frames());
    for (size_t i = 0; i < diff.size(); ++i)
        diff[i] = out.data[0][i] - before.data[0][i];

    // What the corrector added or removed lives inside the segment +/- 5 ms (< -30 dB outside).
    const double inside = energy(out.data[0], seg0, seg1);
    const double leak = energy(diff, 0, seg0 - ms5) + energy(diff, seg1 + ms5, static_cast<int64_t>(diff.size()));
    const double leakDb = db((leak + 1e-30) / inside);
    const double changeDb = db(energy(diff, seg0, seg1) / inside);
    metric("burst correction leakage outside seg+-5ms dB", leakDb);
    metric("burst correction energy inside seg dB", changeDb);
    CHECK(leakDb < -30.0);
    CHECK(changeDb > -60.0); // the corrector really changed the syllable

    // No pre-echo inside the segment: the correction never adds energy to the first or last 10 ms
    // beyond what the uncorrected render has there (+1 dB).
    const auto ms10 = 2 * ms5;
    const double headDb = db(energy(out.data[0], seg0, seg0 + ms10) / energy(before.data[0], seg0, seg0 + ms10));
    const double tailDb = db(energy(out.data[0], seg1 - ms10, seg1) / energy(before.data[0], seg1 - ms10, seg1));
    metric("burst head 10 ms level change dB", headDb);
    metric("burst tail 10 ms level change dB", tailDb);
    CHECK(headDb < 1.0);
    CHECK(tailDb < 1.0);

    const double lvl = maxSegmentLevelChangeDb(before.data[0], out.data[0], a.segs);
    metric("burst max segment level change dB", lvl);
    CHECK(lvl < 1.0);
}

TEST_CASE("formant_track_dropouts: unvoiced track frames inside a run do not comb-filter a 400 Hz vowel",
          "[engine][formant]")
{
    const double sec = 0.8;
    const AudioBuffer in = paddedVowel(400.0, sec);
    const Analysis a = analyse(in);
    const AudioBuffer psola = grainShift(in, a, constCents(700.f));
    const auto correct = [&](const hvda::PitchTrack& tr) {
        AudioBuffer out = psola;
        FormantCorrector(kSr).apply(in, out, tr, constCents(700.f), a.segs, PitchMap{});
        return out;
    };
    const AudioBuffer ref = correct(a.track);

    // Zero the track (unvoiced, hz 0) over the first and last 30 ms of every shiftable run and over a
    // 25 ms stretch mid-run: run-edge onsets and a mid-vowel tracker dropout.
    hvda::PitchTrack dropped = a.track;
    const auto ms = [](double m) { return static_cast<int64_t>(std::llround(m * kSr / 1000.0)); };
    int zeroed = 0;
    for (const auto& s : a.segs)
    {
        if (!shiftable(s.cls))
            continue;
        const int64_t midRun = (s.start + s.end) / 2;
        for (auto& f : dropped.frames)
        {
            const int64_t p = f.samplePos;
            const bool edge = (p >= s.start - ms(5) && p < s.start + ms(30)) || (p >= s.end - ms(30) && p < s.end + ms(5));
            const bool mid = p >= midRun && p < midRun + ms(25);
            if (edge || mid)
            {
                f.voiced = false;
                f.hz = 0.0f;
                ++zeroed;
            }
        }
    }
    REQUIRE(zeroed > 10);
    const AudioBuffer out = correct(dropped);

    checkAgainstIdeal(out, sec, 400.0 * std::pow(2.0, 7.0 / 12.0), kFormants, "dropouts f0=400 +7st");

    // Per 10 ms window over every shiftable run: the dropped-track output stays within -20 dB of the
    // unzeroed run's output (a comb filter up to +/-24 dB would put the difference near 0 dB).
    double worst = -300.0;
    for (const auto& s : a.segs)
    {
        if (!shiftable(s.cls))
            continue;
        for (int64_t w = s.start; w + ms(10) <= s.end; w += ms(5))
        {
            double e = 0.0, d = 0.0;
            for (int64_t i = w; i < w + ms(10); ++i)
            {
                const double r = ref.data[0][static_cast<size_t>(i)], o = out.data[0][static_cast<size_t>(i)];
                e += r * r;
                d += (o - r) * (o - r);
            }
            worst = std::max(worst, db((d + 1e-30) / (e + 1e-30)));
        }
    }
    metric("dropouts worst 10 ms difference vs unzeroed dB", worst);
    CHECK(worst < -20.0);
}
