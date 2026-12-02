// humanize: correct-mode map that keeps a real vocal's motion (task 6.9).
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <hvda/engine/Humanize.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

using hvda::CrudeNote;
using hvda::HumanizeParams;
using hvda::PitchMap;
using hvda::PitchTrack;

namespace
{
constexpr double kSr = 48000.0;
constexpr int kHop = 240; // 5 ms

/// Track from a cents (re A4) contour sampled every hop over [0, sec); NaN = unvoiced.
PitchTrack trackOf(double sec, const std::function<double(double)>& centsAt)
{
    PitchTrack t;
    t.sampleRate = kSr;
    t.hop = kHop;
    for (int64_t p = 0; p < static_cast<int64_t>(sec * kSr); p += kHop)
    {
        const double c = centsAt(static_cast<double>(p) / kSr);
        hvda::PitchFrame f;
        f.samplePos = p;
        f.voiced = std::isfinite(c);
        f.hz = f.voiced ? static_cast<float>(440.0 * std::exp2(c / 1200.0)) : 0.0f;
        f.confidence = f.voiced ? 0.9f : 0.1f;
        t.frames.push_back(f);
    }
    return t;
}

CrudeNote note(double a, double b, double centre)
{
    CrudeNote n;
    n.range = {static_cast<int64_t>(std::lround(a * kSr)), static_cast<int64_t>(std::lround(b * kSr))};
    n.centreCents = static_cast<float>(centre);
    return n;
}

double at(const PitchMap& m, double sec) { return m.centsAtExact(sec * kSr); }

/// The pre-6.9 CLI map (tools/spike/SpikeCli.cpp correctionMap, verbatim logic): one shift per note,
/// +/- 5 ms ramps where notes touch. Kept here only to prove the properties below fail on it.
PitchMap legacyCorrection(const std::vector<CrudeNote>& notes, double sr, double strength)
{
    PitchMap pm;
    const int64_t halfRamp = static_cast<int64_t>(std::lround(0.005 * sr));
    auto push = [&](int64_t pos, float c) {
        if (!pm.cents.empty() && pos <= pm.cents.back().first) pos = pm.cents.back().first + 1;
        pm.cents.emplace_back(pos, c);
    };
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const auto& n = notes[i];
        const double c = n.centreCents;
        const float s = static_cast<float>(strength * (std::round(c / 100.0) * 100.0 - c));
        const bool adjPrev = i > 0 && notes[i - 1].range.end >= n.range.start;
        const bool adjNext = i + 1 < notes.size() && notes[i + 1].range.start <= n.range.end;
        const int64_t mid = (n.range.start + n.range.end) / 2;
        push(std::min(n.range.start + (adjPrev ? halfRamp : 0), mid), s);
        push(std::max(n.range.end - (adjNext ? halfRamp : 0), mid), s);
    }
    return pm;
}

// ---- properties (each must hold for humanizedCorrection and fail for the legacy map) ----

/// Short notes are corrected by the documented curve; long ones fully.
bool shortNotesScaled(const PitchMap& m, const std::vector<CrudeNote>& notes, const std::vector<double>& expectFrac)
{
    bool ok = true;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const double c = notes[i].centreCents, full = std::round(c / 100.0) * 100.0 - c;
        const double mid = 0.5 * static_cast<double>(notes[i].range.start + notes[i].range.end) / kSr;
        ok = ok && std::fabs(at(m, mid) - expectFrac[i] * full) <= 0.5;
    }
    return ok;
}

/// Across a glide the corrected contour c(t) + shift(t) keeps the singer's glide shape:
/// it equals targetA + (targetB - targetA) * phi(t), phi = (c - cA) / (cB - cA), within tolCents.
bool glideShapeKept(const PitchMap& m, const std::function<double(double)>& c, double cA, double cB, double tA, double tB,
                    double t0, double t1, double tolCents)
{
    const double targetA = std::round(cA / 100.0) * 100.0, targetB = std::round(cB / 100.0) * 100.0;
    for (double t = t0; t <= t1; t += 0.005)
    {
        const double phi = std::clamp((c(t) - cA) / (cB - cA), 0.0, 1.0);
        const double want = targetA + (targetB - targetA) * phi;
        if (std::fabs(c(t) + at(m, t) - want) > tolCents)
            return false;
    }
    (void)tA;
    (void)tB;
    return true;
}
} // namespace

TEST_CASE("humanize: short-note weight curve is the documented smoothstep", "[engine][humanize]")
{
    CHECK(hvda::humanizeNoteWeight(0.030) == 0.0);
    CHECK(hvda::humanizeNoteWeight(0.050) == 0.0);
    CHECK(hvda::humanizeNoteWeight(0.100) == Catch::Approx(0.5));
    CHECK(hvda::humanizeNoteWeight(0.075) == Catch::Approx(0.15625));
    CHECK(hvda::humanizeNoteWeight(0.125) == Catch::Approx(0.84375));
    CHECK(hvda::humanizeNoteWeight(0.150) == 1.0);
    CHECK(hvda::humanizeNoteWeight(0.400) == 1.0);
    for (double d = 0.0; d < 0.3; d += 0.001) // monotone
        CHECK(hvda::humanizeNoteWeight(d + 0.001) >= hvda::humanizeNoteWeight(d));
}

TEST_CASE("humanize: short notes are pulled less than long ones (fails on the legacy map)", "[engine][humanize]")
{
    // Four separate notes (unvoiced gaps between), each 40 c flat of its semitone: 60, 100, 150, 400 ms.
    const std::vector<CrudeNote> notes = {note(0.10, 0.16, -1040), note(0.30, 0.40, -1040), note(0.60, 0.75, -1040),
                                          note(1.00, 1.40, -1040)};
    const auto track = trackOf(1.5, [](double t) {
        const bool v = (t >= 0.10 && t < 0.16) || (t >= 0.30 && t < 0.40) || (t >= 0.60 && t < 0.75) || (t >= 1.0 && t < 1.4);
        return v ? -1040.0 : NAN;
    });
    const std::vector<double> frac = {hvda::humanizeNoteWeight(0.06), 0.5, 1.0, 1.0};
    const PitchMap human = hvda::humanizedCorrection(notes, track, kSr);
    CHECK(shortNotesScaled(human, notes, frac));
    CHECK(at(human, 0.35) == Catch::Approx(20.0).margin(0.5)); // 100 ms: half of +40 c
    CHECK(at(human, 1.20) == Catch::Approx(40.0).margin(0.01));
    CHECK_FALSE(shortNotesScaled(legacyCorrection(notes, kSr, 1.0), notes, frac)); // pre-fix: every note fully pulled

    HumanizeParams half;
    half.strength = 0.5;
    CHECK(at(hvda::humanizedCorrection(notes, track, kSr, half), 1.20) == Catch::Approx(20.0).margin(0.01));
}

TEST_CASE("humanize: a transition follows the singer's glide shape, not a 10 ms ramp (fails on the legacy map)", "[engine][humanize]")
{
    // Note A 40 c flat of -1000, a 70 ms raised-cosine glide to note B 40 c sharp of -800 (shifts +40 and
    // -40: an 80 c change of shift across the transition), vibrato throughout.
    const double cA = -1040.0, cB = -760.0, g0 = 0.465, g1 = 0.535; // boundary midway at 0.5 s
    const auto c = [=](double t) {
        if (t < g0) return cA + 6.0 * std::sin(2 * M_PI * 5.5 * t); // vibrato inside the note
        if (t >= g1) return cB + 6.0 * std::sin(2 * M_PI * 5.5 * t);
        const double x = (t - g0) / (g1 - g0);
        const double vib = 6.0 * std::sin(2 * M_PI * 5.5 * t);
        return cA + (cB - cA) * (0.5 - 0.5 * std::cos(M_PI * x)) + vib;
    };
    const auto track = trackOf(1.0, c);
    const std::vector<CrudeNote> notes = {note(0.10, 0.50, cA), note(0.50, 0.90, cB)};
    const PitchMap human = hvda::humanizedCorrection(notes, track, kSr);
    const PitchMap legacy = legacyCorrection(notes, kSr, 1.0);

    // Shift held inside each note (vibrato and drift kept: the whole note moves by one amount).
    CHECK(at(human, 0.20) == Catch::Approx(-1000.0 - cA).margin(1e-3));
    CHECK(at(human, 0.40) == Catch::Approx(-1000.0 - cA).margin(1e-3));
    CHECK(at(human, 0.60) == Catch::Approx(-800.0 - cB).margin(1e-3));
    CHECK(at(human, 0.85) == Catch::Approx(-800.0 - cB).margin(1e-3));

    // Glide shape kept within 10 c over the whole glide: inside the 10-90 % region the contour is an
    // affine image of the source glide; the held edges (progress < 10 % or > 90 %) leave at most
    // 0.1 x the 80 c shift change. The legacy map's 10 ms step misses the shape by up to ~40 c.
    CHECK(glideShapeKept(human, c, cA, cB, g0, g1, g0 + 0.005, g1 - 0.005, 10.0));
    CHECK_FALSE(glideShapeKept(legacy, c, cA, cB, g0, g1, g0 + 0.005, g1 - 0.005, 10.0));

    // The shift changes over (most of) the 70 ms glide, so its steepest slope is far below the
    // legacy ramp's (80 c in 10 ms = 8 c/ms).
    double maxSlopeH = 0, maxSlopeL = 0;
    for (double t = 0.40; t < 0.60; t += 0.001)
    {
        maxSlopeH = std::max(maxSlopeH, std::fabs(at(human, t + 0.001) - at(human, t)));
        maxSlopeL = std::max(maxSlopeL, std::fabs(at(legacy, t + 0.001) - at(legacy, t)));
    }
    CHECK(maxSlopeL > 6.0);
    CHECK(maxSlopeH < 2.5);
}

namespace
{
/// How much of the vibrato the shift adds over [t0, t1] (1 ms steps): the regression slope of the
/// shift's steps on the vibrato's steps, means removed (a linear ramp only moves the mean). The output
/// vibrato gain is 1 + slope.
double addedVibratoSlope(const PitchMap& m, const std::function<double(double)>& vib, double t0, double t1)
{
    std::vector<double> ds, dv;
    for (double t = t0; t + 0.001 <= t1; t += 0.001)
    {
        ds.push_back(at(m, t + 0.001) - at(m, t));
        dv.push_back(vib(t + 0.001) - vib(t));
    }
    double ms = 0, mv = 0;
    for (size_t k = 0; k < ds.size(); ++k) { ms += ds[k]; mv += dv[k]; }
    ms /= static_cast<double>(ds.size());
    mv /= static_cast<double>(ds.size());
    double cov = 0, var = 0;
    for (size_t k = 0; k < ds.size(); ++k) { cov += (ds[k] - ms) * (dv[k] - mv); var += (dv[k] - mv) * (dv[k] - mv); }
    return cov / var;
}

/// Back-and-forth motion of the shift over [t0, t1]: total variation minus the net change.
double excessVariation(const PitchMap& m, double t0, double t1)
{
    double tv = 0;
    for (double t = t0; t + 0.001 <= t1; t += 0.001)
        tv += std::fabs(at(m, t + 0.001) - at(m, t));
    return tv - std::fabs(at(m, t1) - at(m, t0));
}
} // namespace

TEST_CASE("humanize: deep vibrato on a small interval is neither inverted nor amplified (fails before fix round 1)", "[engine][humanize]")
{
    // +/-45 c, 5.5 Hz vibrato throughout; a 140 ms glide between touching notes. Two cases with opposite-sign
    // shifts: 80 c interval with shifts +40 -> -40 (the affine follow shrank or inverted the vibrato)
    // and 120 c interval with shifts -40 -> +40 (amplified). Output vibrato gain in the
    // transition stays within [0.6, 1.4] (sign kept); pre-fix code gives 0.17 and 1.52.
    for (const auto& ab : {std::pair<double, double>{-1040.0, -960.0}, std::pair<double, double>{-1060.0, -940.0}})
    {
        const double cA = ab.first, cB = ab.second;
        const double g0 = 0.43, g1 = 0.57; // 140 ms glide
        const auto vib = [](double t) { return 45.0 * std::sin(2 * M_PI * 5.5 * t + 0.7); };
        const auto c = [=](double t) {
            if (t < g0) return cA + vib(t);
            if (t >= g1) return cB + vib(t);
            const double x = (t - g0) / (g1 - g0);
            return cA + (cB - cA) * (0.5 - 0.5 * std::cos(M_PI * x)) + vib(t);
        };
        const auto track = trackOf(1.0, c);
        const std::vector<CrudeNote> notes = {note(0.10, 0.50, cA), note(0.50, 0.90, cB)};
        const PitchMap m = hvda::humanizedCorrection(notes, track, kSr);
        // Region where the shift changes (always inside +/- 80 ms of the boundary).
        double r0 = 1.0, r1 = 0.0;
        const double sA = at(m, 0.2), sB = at(m, 0.8);
        for (double t = 0.40; t < 0.60; t += 0.001)
            if (std::fabs(at(m, t) - sA) > 1e-3 && std::fabs(at(m, t) - sB) > 1e-3)
            {
                r0 = std::min(r0, t);
                r1 = std::max(r1, t);
            }
        INFO("cA " << cA << " cB " << cB << " region " << r0 << ".." << r1);
        REQUIRE(r1 > r0);
        const double g = 1.0 + addedVibratoSlope(m, vib, r0, r1);
        double vibTv = 0;
        for (double t = r0; t + 0.001 <= r1; t += 0.001)
            vibTv += std::fabs(vib(t + 0.001) - vib(t));
        const double wob = excessVariation(m, 0.42, 0.58);
        INFO("vibrato gain " << g << ", shift back-and-forth " << wob << " c, vibrato travel in region " << vibTv << " c");
        CHECK(g >= 0.6); // cap: 1 +/- maxContourGain (0.4)
        CHECK(g <= 1.4);
        // The shift's own back-and-forth is at most half the vibrato's travel in the region.
        CHECK(wob <= 0.5 * vibTv + 0.5);
    }
}

TEST_CASE("humanize: notes too close for a glide get a 50 ms ramp; gaps need none", "[engine][humanize]")
{
    // Two touching notes 20 c apart (no glide to follow) then a separate note after a gap.
    const auto track = trackOf(1.4, [](double t) { return t < 0.8 ? (t < 0.4 ? -1030.0 : -1010.0) : (t >= 1.0 ? -770.0 : NAN); });
    const std::vector<CrudeNote> notes = {note(0.0, 0.4, -1030), note(0.4, 0.8, -1010), note(1.0, 1.4, -770)};
    const PitchMap m = hvda::humanizedCorrection(notes, track, kSr);
    CHECK(at(m, 0.37) == Catch::Approx(30.0).margin(1e-3));
    CHECK(at(m, 0.40) == Catch::Approx(20.0).margin(0.5)); // midway through the ramp
    CHECK(at(m, 0.43) == Catch::Approx(10.0).margin(1e-3));
    CHECK(at(m, 0.70) == Catch::Approx(10.0).margin(1e-3));
    CHECK(at(m, 1.10) == Catch::Approx(-30.0).margin(1e-3));
    for (size_t k = 1; k < m.cents.size(); ++k)
        CHECK(m.cents[k].first > m.cents[k - 1].first);
}

TEST_CASE("humanize: fast delivery (many short touching notes) keeps knots ordered and shifts bounded", "[engine][humanize]")
{
    // 12 notes of 60-140 ms alternating up and down by 150 c with 20 ms glides: rap-like.
    std::vector<CrudeNote> notes;
    std::vector<std::pair<double, double>> span;
    double t = 0.05;
    for (int i = 0; i < 12; ++i)
    {
        const double d = 0.06 + 0.008 * (i % 11);
        const double centre = -1000.0 + (i % 2 ? 150.0 : 0.0) + 7.0 * (i % 3) - 10.0;
        notes.push_back(note(t, t + d, centre));
        span.emplace_back(t, t + d);
        t += d;
    }
    const auto track = trackOf(t + 0.1, [&](double x) -> double {
        for (size_t i = 0; i < span.size(); ++i)
            if (x >= span[i].first && x < span[i].second) return static_cast<double>(notes[i].centreCents);
        return NAN;
    });
    const PitchMap m = hvda::humanizedCorrection(notes, track, kSr);
    for (size_t k = 1; k < m.cents.size(); ++k)
        CHECK(m.cents[k].first > m.cents[k - 1].first);
    for (const auto& kn : m.cents)
        CHECK(std::fabs(kn.second) <= 50.0f);
    // Every note is under 150 ms, so every held shift is below the full correction.
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const double full = std::round(notes[i].centreCents / 100.0) * 100.0 - notes[i].centreCents;
        const double mid = 0.5 * (span[i].first + span[i].second);
        CHECK(std::fabs(at(m, mid)) <= std::fabs(full) + 1e-6);
    }
}

TEST_CASE("humanize: a near-instant source jump gets a 20 ms ramp, never a one-frame step", "[engine][humanize]")
{
    // The source jumps 280 c between two 5 ms frames at 0.5 s; shifts +40 / -40.
    const auto track = trackOf(1.0, [](double t) { return t < 0.5 ? -1040.0 : -760.0; });
    const std::vector<CrudeNote> notes = {note(0.1, 0.5, -1040), note(0.5, 0.9, -760)};
    const PitchMap m = hvda::humanizedCorrection(notes, track, kSr);
    double maxSlope = 0;
    for (double t = 0.4; t < 0.6; t += 0.001)
        maxSlope = std::max(maxSlope, std::fabs(at(m, t + 0.001) - at(m, t)));
    CHECK(maxSlope <= 80.0 / 20.0 + 1e-6);
    CHECK(at(m, 0.48) == Catch::Approx(40.0).margin(1e-3));
    CHECK(at(m, 0.52) == Catch::Approx(-40.0).margin(1e-3));
}

TEST_CASE("humanize: pure function, empty input", "[engine][humanize]")
{
    CHECK(hvda::humanizedCorrection({}, PitchTrack{}, kSr).cents.empty());
    const auto track = trackOf(1.0, [](double t) { return t < 0.5 ? -1030.0 : -820.0; });
    const std::vector<CrudeNote> notes = {note(0.0, 0.5, -1030), note(0.5, 1.0, -820)};
    const PitchMap a = hvda::humanizedCorrection(notes, track, kSr), b = hvda::humanizedCorrection(notes, track, kSr);
    CHECK(a.cents == b.cents);
}
