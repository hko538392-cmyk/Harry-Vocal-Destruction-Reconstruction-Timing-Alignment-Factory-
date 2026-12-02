#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Maps.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace sig = hvda::signals;
using hvda::AudioBuffer;
using hvda::GrainEngine;
using hvda::PitchMap;
using hvda::PitchMarks;
using hvda::Segment;
using hvda::SegmentClass;
using hvda::TimeMap;

namespace
{
constexpr std::array<double, 3> kFormants = {700.0, 1200.0, 2600.0};
constexpr std::array<double, 3> kRates = {44100.0, 48000.0, 96000.0};
constexpr double kPad = 0.2; // seconds of silence around test material
constexpr double kPi = 3.14159265358979323846;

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

/// Analysis of channel 0 (callers pass the mid signal; for the mono fixtures that is the signal).
Analysis analyse(const AudioBuffer& b)
{
    const float* x = b.data[0].data();
    const auto track = hvda::trackPitch(x, b.frames(), b.sampleRate);
    Analysis a;
    a.segs = hvda::classifySegments(x, b.frames(), b.sampleRate, track);
    a.pm = hvda::findPitchMarks(x, b.frames(), b.sampleRate, track, a.segs);
    return a;
}

AudioBuffer padded(const AudioBuffer& b)
{
    return sig::concat({sig::silence(kPad, b.sampleRate), b, sig::silence(kPad, b.sampleRate)});
}

PitchMap constCents(float c) { return PitchMap{{{0, c}}}; }

TimeMap stretch(int64_t n, double factor)
{
    return TimeMap{{{0, 0}, {n, static_cast<int64_t>(std::llround(static_cast<double>(n) * factor))}}};
}

AudioBuffer render(const AudioBuffer& in, const Analysis& a, const PitchMap& p, const TimeMap& t)
{
    GrainEngine eng(in.sampleRate);
    AudioBuffer out;
    eng.process(in, a.pm, a.segs, p, t, out, 0, eng.outputLength(in, a.segs, p, t));
    return out;
}

/// Median f0 (voiced tracker frames) over [from, to) seconds of channel 0.
double medianHz(const AudioBuffer& b, double from, double to)
{
    const auto tr = hvda::trackPitch(b.data[0].data(), b.frames(), b.sampleRate);
    std::vector<double> hz;
    for (const auto& f : tr.frames)
        if (f.voiced && f.samplePos >= from * b.sampleRate && f.samplePos < to * b.sampleRate)
            hz.push_back(f.hz);
    if (hz.empty())
        return 0.0;
    std::nth_element(hz.begin(), hz.begin() + static_cast<long>(hz.size() / 2), hz.end());
    return hz[hz.size() / 2];
}

double cents(double hz, double ref) { return 1200.0 * std::log2(hz / ref); }

// ---- spectral helpers ---------------------------------------------------------------------------

void fft(std::vector<std::complex<double>>& a)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1)
    {
        const double ang = -2.0 * kPi / static_cast<double>(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len)
        {
            std::complex<double> w(1.0);
            for (size_t k = 0; k < len / 2; ++k)
            {
                const auto u = a[i + k];
                const auto v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

size_t pow2AtLeast(size_t n)
{
    size_t p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

/// Welch power spectrum (Hann frames of `frame` samples, 50% hop) of x[from, to).
std::vector<double> welch(const std::vector<float>& x, size_t from, size_t to, size_t frame)
{
    std::vector<double> acc(frame / 2 + 1, 0.0);
    std::vector<std::complex<double>> buf(frame);
    for (size_t s = from; s + frame <= to; s += frame / 2)
    {
        for (size_t i = 0; i < frame; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(frame));
            buf[i] = w * x[s + i];
        }
        fft(buf);
        for (size_t k = 0; k < acc.size(); ++k)
            acc[k] += std::norm(buf[k]);
    }
    return acc;
}

/// Energy below hz in the whole signal (one zero-padded FFT).
double energyBelow(const std::vector<float>& x, double sr, double hz)
{
    std::vector<std::complex<double>> buf(pow2AtLeast(x.size()));
    for (size_t i = 0; i < x.size(); ++i)
        buf[i] = x[i];
    fft(buf);
    double e = 0.0;
    for (size_t k = 0; static_cast<double>(k) * sr / static_cast<double>(buf.size()) < hz; ++k)
        e += std::norm(buf[k]) * (k == 0 ? 1.0 : 2.0);
    return e;
}

/// 4th-order Butterworth highpass (two biquads) at fc.
std::vector<double> highpass(const std::vector<float>& x, double sr, double fc)
{
    std::vector<double> y(x.begin(), x.end());
    const double qs[2] = {0.54119610, 1.30656296};
    for (double q : qs)
    {
        const double w0 = 2.0 * kPi * fc / sr, al = std::sin(w0) / (2.0 * q), c = std::cos(w0);
        const double a0 = 1.0 + al;
        const double b0 = (1.0 + c) / 2.0 / a0, b1 = -(1.0 + c) / a0, b2 = b0, a1 = -2.0 * c / a0, a2 = (1.0 - al) / a0;
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& s : y)
        {
            const double v = b0 * s + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = s;
            y2 = y1;
            y1 = v;
            s = v;
        }
    }
    return y;
}

/// Click measure at output position `pos`: the loudest > 2 kHz energy of any 2 ms window covering
/// [pos - 6 ms, pos + 6 ms) (the 5 ms crossfade or join plus margin) over the loudest 2 ms window in the
/// surrounding 20 ms each side ([pos - 26, pos - 6) and [pos + 6, pos + 26) ms), in dB. A click is a
/// transient louder than anything around it; comparing against the loudest surrounding window (rather
/// than the 20 ms mean) keeps natural pulse-rate energy (fry pulses, vowel onsets) from reading as one.
double clickDb(const std::vector<double>& hf, double sr, int64_t pos)
{
    const auto ms = [&](double m) { return static_cast<int64_t>(std::llround(m * sr / 1000.0)); };
    const int64_t w = ms(2.0), hop = std::max<int64_t>(1, ms(0.5));
    const auto energy = [&](int64_t s) {
        double e = 0.0;
        for (int64_t i = std::max<int64_t>(0, s); i < std::min<int64_t>(static_cast<int64_t>(hf.size()), s + w); ++i)
            e += hf[static_cast<size_t>(i)] * hf[static_cast<size_t>(i)];
        return e;
    };
    double atB = 0.0, ref = 1e-14;
    for (int64_t s = pos - ms(6.0); s + w <= pos + ms(6.0); s += hop)
        atB = std::max(atB, energy(s));
    for (int64_t s = pos - ms(26.0); s + w <= pos - ms(6.0); s += hop)
        ref = std::max(ref, energy(s));
    for (int64_t s = pos + ms(6.0); s + w <= pos + ms(26.0); s += hop)
        ref = std::max(ref, energy(s));
    return 10.0 * std::log10((atB + 1e-14) / ref);
}

/// Max deviation (dB) from the median of RMS over windows of `win` samples (hop 5 ms) across the
/// vowel interior [kPad + 0.1, kPad + 0.7) s.
double rmsRipple(const std::vector<float>& y, double sr, double win)
{
    const auto w = static_cast<size_t>(std::llround(win)), hop = static_cast<size_t>(0.005 * sr);
    std::vector<double> db;
    for (size_t s = static_cast<size_t>((kPad + 0.1) * sr); s + w <= static_cast<size_t>((kPad + 0.7) * sr); s += hop)
    {
        double e = 0.0;
        for (size_t i = s; i < s + w; ++i)
            e += static_cast<double>(y[i]) * y[i];
        db.push_back(10.0 * std::log10(e / static_cast<double>(w) + 1e-30));
    }
    std::sort(db.begin(), db.end());
    const double med = db[db.size() / 2];
    return std::max(db.back() - med, med - db.front());
}

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

/// Mean pulse rate (Hz) of an impulse-like signal in [from, to) samples: local maxima of |y| that are
/// the largest within +/- 5 ms and >= 40% of the span maximum; (last - first) / (count - 1).
double pulseRateHz(const std::vector<float>& y, double sr, int64_t from, int64_t to)
{
    const auto r = static_cast<int64_t>(0.005 * sr);
    float mx = 0.f;
    for (int64_t i = from; i < to; ++i)
        mx = std::max(mx, std::abs(y[static_cast<size_t>(i)]));
    std::vector<int64_t> pk;
    for (int64_t i = from + r; i < to - r; ++i)
    {
        const float v = std::abs(y[static_cast<size_t>(i)]);
        if (v < 0.4f * mx)
            continue;
        bool best = true;
        for (int64_t j = i - r; j <= i + r && best; ++j)
            best = std::abs(y[static_cast<size_t>(j)]) < v || (j >= i && std::abs(y[static_cast<size_t>(j)]) <= v);
        if (best)
            pk.push_back(i);
    }
    if (pk.size() < 3)
        return 0.0;
    return sr * static_cast<double>(pk.size() - 1) / static_cast<double>(pk.back() - pk.front());
}

/// Steady RMS of y over [from, to) seconds.
double rmsOver(const std::vector<float>& y, double sr, double from, double to)
{
    double e = 0.0;
    const auto a = static_cast<size_t>(from * sr), b = static_cast<size_t>(to * sr);
    for (size_t i = a; i < b; ++i)
        e += static_cast<double>(y[i]) * y[i];
    return std::sqrt(e / static_cast<double>(b - a));
}

/// > 2 kHz energy of the loudest 2 ms window covering [pos - 6, pos + 6) ms.
double boundaryHfEnergy(const std::vector<double>& hf, double sr, int64_t pos)
{
    const auto ms = [&](double m) { return static_cast<int64_t>(std::llround(m * sr / 1000.0)); };
    const int64_t w = ms(2.0), hop = std::max<int64_t>(1, ms(0.5));
    double best = 0.0;
    for (int64_t s = pos - ms(6.0); s + w <= pos + ms(6.0); s += hop)
    {
        double e = 0.0;
        for (int64_t i = s; i < s + w; ++i)
            e += hf[static_cast<size_t>(i)] * hf[static_cast<size_t>(i)];
        best = std::max(best, e);
    }
    return best;
}

/// The brief's literal reading: the loudest 2 ms > 2 kHz window covering [pos - 6, pos + 6) ms over the
/// mean 2 ms energy of the surrounding 20 ms ([pos - 16, pos - 6) and [pos + 6, pos + 16) ms), in dB.
double clickMeanRefDb(const std::vector<double>& hf, double sr, int64_t pos)
{
    const auto ms = [&](double m) { return static_cast<int64_t>(std::llround(m * sr / 1000.0)); };
    double e = 0.0;
    for (int64_t i = pos - ms(16.0); i < pos - ms(6.0); ++i)
        e += hf[static_cast<size_t>(i)] * hf[static_cast<size_t>(i)];
    for (int64_t i = pos + ms(6.0); i < pos + ms(16.0); ++i)
        e += hf[static_cast<size_t>(i)] * hf[static_cast<size_t>(i)];
    const double meanPer2ms = e / 10.0; // 20 ms of samples = ten 2 ms windows
    return 10.0 * std::log10((boundaryHfEnergy(hf, sr, pos) + 1e-14) / (meanPer2ms + 1e-14));
}

/// A rigid segment minus the 5 ms crossfade zones the engine places inside it next to shiftable
/// neighbours (the brief's "minus crossfades").
std::pair<int64_t, int64_t> rigidCore(const std::vector<Segment>& segs, size_t i, double sr)
{
    const auto z = static_cast<int64_t>(std::llround(0.005 * sr));
    int64_t s0 = segs[i].start, s1 = segs[i].end;
    if (i > 0 && shiftable(segs[i - 1].cls))
        s0 += z;
    if (i + 1 < segs.size() && shiftable(segs[i + 1].cls))
        s1 -= z;
    return {s0, std::max(s0, s1)};
}

bool bitIdentical(const std::vector<float>& a, size_t aOff, const std::vector<float>& b, size_t bOff, size_t n)
{
    return std::memcmp(a.data() + aOff, b.data() + bOff, n * sizeof(float)) == 0;
}
} // namespace

TEST_CASE("Maps: piecewise-linear pitch and time maps", "[engine]")
{
    PitchMap p;
    CHECK(p.centsAt(12345) == 0.f);
    p.cents = {{100, 0.f}, {200, 100.f}};
    CHECK(p.centsAt(0) == 0.f);
    CHECK(p.centsAt(150) == 50.f);
    CHECK(p.centsAt(1000) == 100.f);

    TimeMap t;
    CHECK(t.outAt(777) == 777);
    CHECK(t.srcAt(777) == 777);
    t.srcToOut = {{1000, 1000}, {2000, 3000}};
    CHECK(t.outAt(500) == 500);   // slope-1 before the first knot
    CHECK(t.outAt(1500) == 2000); // 2x inside
    CHECK(t.outAt(2500) == 3500); // slope-1 after the last knot
    CHECK(t.srcAt(2000) == 1500);
    CHECK(t.srcAt(3500) == 2500);
    t.srcToOut = {{0, 100}};
    CHECK(t.outAt(50) == 150);
    CHECK(t.srcAt(150) == 50);
}

TEST_CASE("grain_shift_accuracy: vowel(220) shifted by +/-1,3,5,7 st lands within 5 c", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = padded(sig::vowel(220.0, kFormants, 0.8, sr));
        const auto a = analyse(in);
        for (int st : {-7, -5, -3, -1, 1, 3, 5, 7})
        {
            const auto out = render(in, a, constCents(100.f * static_cast<float>(st)), {});
            const double target = 220.0 * std::pow(2.0, st / 12.0);
            const double c = cents(medianHz(out, kPad + 0.1, kPad + 0.7), target);
            metric("shift_err_cents st=" + std::to_string(st), sr, c);
            CHECK(std::abs(c) <= 5.0);
        }
    }
}

TEST_CASE("grain_zero_map_bit_identical: empty or all-zero maps copy the input bit for bit", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = sig::basicSequence(sr);
        const auto a = analyse(in);
        const auto n = static_cast<int64_t>(in.frames());
        const auto out1 = render(in, a, {}, {});
        REQUIRE(out1.frames() == in.frames());
        CHECK(bitIdentical(out1.data[0], 0, in.data[0], 0, in.frames()));
        const auto out2 = render(in, a, PitchMap{{{0, 0.f}, {n / 2, 0.f}, {n, 0.f}}}, TimeMap{{{0, 0}, {n / 3, n / 3}, {n, n}}});
        REQUIRE(out2.frames() == in.frames());
        CHECK(bitIdentical(out2.data[0], 0, in.data[0], 0, in.frames()));
    }
}

TEST_CASE("grain_1cent_transparent: +1 c is spectrally transparent (LSD < 0.5 dB)", "[engine]")
{
    // Log-spectral distance between Welch power spectra (Hann frames ~43 ms, 50% hop) over the vowel,
    // on bins 50 Hz - 10 kHz whose reference power is within 60 dB of the maximum (the floor keeps
    // empty bins between harmonics from dominating). The reference is the ideal result, the same vowel
    // synthesised 1 c higher: against the unshifted input even that ideal scores ~1 dB (harmonic k moves
    // 0.06 k Hz, which reshapes the inter-harmonic valleys), so transparency is "indistinguishable from
    // a perfect +1 c", and the input-vs-ideal distance is logged as the measurement's own floor.
    const auto lsd = [](const std::vector<double>& pi, const std::vector<double>& po, double sr, size_t frame) {
        const double mx = *std::max_element(pi.begin(), pi.end());
        double s = 0.0;
        int cnt = 0;
        for (size_t k = 0; k < pi.size(); ++k)
        {
            const double hz = static_cast<double>(k) * sr / static_cast<double>(frame);
            if (hz < 50.0 || hz > 10000.0 || pi[k] < mx * 1e-6)
                continue;
            const double d = 10.0 * std::log10((po[k] + 1e-30) / pi[k]);
            s += d * d;
            ++cnt;
        }
        REQUIRE(cnt > 20);
        return std::sqrt(s / cnt);
    };
    for (double sr : kRates)
    {
        const auto in = padded(sig::vowel(220.0, kFormants, 0.8, sr));
        const auto ideal = padded(sig::vowel(220.0 * std::pow(2.0, 1.0 / 1200.0), kFormants, 0.8, sr));
        const auto a = analyse(in);
        const auto out = render(in, a, constCents(1.f), {});
        REQUIRE(out.frames() == in.frames());
        const size_t frame = pow2AtLeast(static_cast<size_t>(0.04 * sr));
        const auto from = static_cast<size_t>(kPad * sr), to = static_cast<size_t>((kPad + 0.8) * sr);
        const auto pi = welch(ideal.data[0], from, to, frame), po = welch(out.data[0], from, to, frame);
        metric("lsd_input_vs_ideal_floor_db", sr, lsd(welch(in.data[0], from, to, frame), pi, sr, frame));
        const double d = lsd(pi, po, sr, frame);
        metric("lsd_1cent_db", sr, d);
        CHECK(d < 0.5);
    }
}

TEST_CASE("grain_unvoiced_untouched: +700 c leaves Unvoiced/Breath/Silence bit-identical (#1)", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = sig::basicSequence(sr);
        const auto a = analyse(in);
        const auto out = render(in, a, constCents(700.f), {});
        REQUIRE(out.frames() == in.frames());
        int unvoiced = 0;
        for (size_t i = 0; i < a.segs.size(); ++i)
        {
            if (shiftable(a.segs[i].cls))
                continue;
            unvoiced += a.segs[i].cls == SegmentClass::Unvoiced;
            const auto [s0, s1] = rigidCore(a.segs, i, sr);
            CHECK(bitIdentical(out.data[0], static_cast<size_t>(s0), in.data[0], static_cast<size_t>(s0), static_cast<size_t>(s1 - s0)));
        }
        CHECK(unvoiced >= 1);
        // ...and the vowels really were shifted.
        CHECK(std::abs(cents(medianHz(out, 0.4, 0.7), 220.0 * std::pow(2.0, 7.0 / 12.0))) <= 5.0);
    }
}

TEST_CASE("grain_amplitude_flat: vowel(200) at -12..+12 st has 10 ms RMS ripple within 1 dB", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = padded(sig::vowel(200.0, kFormants, 0.8, sr));
        const auto a = analyse(in);
        for (int st : {-12, -7, -5, 5, 7, 12})
        {
            const auto out = render(in, a, constCents(100.f * static_cast<float>(st)), {});
            const double f0 = 200.0 * std::pow(2.0, st / 12.0);
            const auto ideal = padded(sig::vowel(f0, kFormants, 0.8, sr));
            // Primary: "10 ms" RMS over a whole number of output periods (the multiple of the period
            // nearest 10 ms), so a perfectly periodic signal reads flat and only real amplitude
            // modulation (window-sum ripple, dropped/doubled grains) counts. A fixed 10 ms window
            // ripples by itself whenever it is not a whole number of periods: the ideal vowel at -7 st
            // reads ~1.7 dB on it. Secondary guard: on that literal fixed-10 ms measure the engine is
            // no worse than the ideal signal + 0.5 dB.
            const double period = sr / f0;
            const double syncWin = std::max(1.0, std::round(0.010 * sr / period)) * period;
            const double dev = rmsRipple(out.data[0], sr, syncWin);
            const double lit = rmsRipple(out.data[0], sr, 0.010 * sr), litIdeal = rmsRipple(ideal.data[0], sr, 0.010 * sr);
            metric("rms_ripple_sync_db st=" + std::to_string(st), sr, dev);
            metric("rms_ripple_fixed10ms_db st=" + std::to_string(st), sr, lit);
            metric("rms_ripple_fixed10ms_ideal_db st=" + std::to_string(st), sr, litIdeal);
            CHECK(dev <= 1.0);
            CHECK(lit <= std::max(1.0, litIdeal + 0.5));
        }
    }
}

TEST_CASE("grain_dc_rumble: DC 0.1 + 25 Hz rumble survive a +3 st shift (< 60 Hz within 1 dB)", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = sig::withDcAndRumble(padded(sig::vowel(220.0, kFormants, 0.8, sr)), 0.1, 25.0, -12.0);
        const auto a = analyse(in);
        const auto out = render(in, a, constCents(300.f), {});
        REQUIRE(out.frames() == in.frames());
        const double d = 10.0 * std::log10(energyBelow(out.data[0], sr, 60.0) / energyBelow(in.data[0], sr, 60.0));
        metric("lf_energy_delta_db", sr, d);
        CHECK(std::abs(d) <= 1.0);
    }
}

TEST_CASE("grain_no_clicks: no > 2 kHz transient at segment boundaries when shifting", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = sig::basicSequence(sr);
        const auto a = analyse(in);
        for (float c : {-700.f, -300.f, 300.f, 700.f})
        {
            const auto out = render(in, a, constCents(c), {});
            const auto hf = highpass(out.data[0], sr, 2000.0);
            double worst = -1e9;
            for (size_t i = 1; i < a.segs.size(); ++i)
                worst = std::max(worst, clickDb(hf, sr, a.segs[i].start));
            metric("click_db cents=" + std::to_string(static_cast<int>(c)), sr, worst);
            CHECK(worst <= 3.0);
        }
    }
}

TEST_CASE("grain_fry_joins_no_click: vowel->fry->vowel at +300 c has no click at the joins", "[engine]")
{
    for (double sr : kRates)
    {
        sig::FryOptions fo;
        const auto in = padded(sig::concat({sig::vowel(150.0, kFormants, 0.4, sr), sig::fry(0.3, sr, fo),
                                            sig::vowel(150.0, kFormants, 0.4, sr)}));
        const auto a = analyse(in);
        int creak = 0;
        for (const auto& s : a.segs)
            creak += s.cls == SegmentClass::Creak;
        CHECK(creak >= 1);
        const auto out = render(in, a, constCents(300.f), {});
        const auto hf = highpass(out.data[0], sr, 2000.0);
        double worst = -1e9;
        for (size_t i = 1; i < a.segs.size(); ++i)
            worst = std::max(worst, clickDb(hf, sr, a.segs[i].start));
        metric("fry_join_click_db", sr, worst);
        CHECK(worst <= 3.0);
    }
}

TEST_CASE("grain_missing_mark_no_click: a skipped pitch mark is bridged by a virtual mark", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = padded(sig::vowel(220.0, kFormants, 0.8, sr));
        auto a = analyse(in);
        const Analysis full = a;
        REQUIRE(a.pm.marks.size() > 100);
        // Drop one mark mid-vowel and one in the last 20 ms of the last voiced segment (the known
        // end-of-vowel skip, Task 5.5 carry-forward).
        int64_t voicedEnd = 0;
        for (const auto& s : a.segs)
            if (s.cls == SegmentClass::Voiced)
                voicedEnd = s.end;
        auto& m = a.pm.marks;
        const size_t mid = m.size() / 2;
        const int64_t gapMid = m[mid];
        size_t late = m.size() - 1;
        while (late > 0 && m[late] > voicedEnd - static_cast<int64_t>(0.010 * sr))
            --late;
        const int64_t gapLate = m[late];
        m.erase(m.begin() + static_cast<long>(late));
        m.erase(m.begin() + static_cast<long>(mid));
        for (float c : {-300.f, 300.f})
        {
            const auto out = render(in, a, constCents(c), {});
            const auto hf = highpass(out.data[0], sr, 2000.0);
            const double cm = clickDb(hf, sr, gapMid), cl = clickDb(hf, sr, gapLate);
            metric("missing_mark_click_db mid cents=" + std::to_string(static_cast<int>(c)), sr, cm);
            metric("missing_mark_click_db late cents=" + std::to_string(static_cast<int>(c)), sr, cl);
            CHECK(cm <= 3.0);
            CHECK(cl <= 3.0);
            // The bridge itself: a dropped mark is a period glitch rather than an HF click, so also
            // require the render to match the full-marks render (a stretched grain would drop a pulse
            // and shift every later one): residual <= -20 dB of the signal in every 10 ms window. The
            // last 20 ms before the cut are excluded: the real marks there are themselves irregular
            // (e.g. intervals 201/200/210/202/189 vs a true 200.45 at 44.1 kHz), so the reference is
            // not ground truth; the late gap is covered by the click check above.
            const auto ref = render(in, full, constCents(c), {});
            const auto w = static_cast<size_t>(0.010 * sr);
            double worst = -200.0;
            for (size_t s0 = static_cast<size_t>(kPad * sr); s0 + w <= static_cast<size_t>(voicedEnd - static_cast<int64_t>(0.020 * sr)); s0 += w / 2)
            {
                double e = 0.0, d = 0.0;
                for (size_t i = s0; i < s0 + w; ++i)
                {
                    e += static_cast<double>(ref.data[0][i]) * ref.data[0][i];
                    const double df = static_cast<double>(out.data[0][i]) - ref.data[0][i];
                    d += df * df;
                }
                if (e > 1e-6 * static_cast<double>(w))
                    worst = std::max(worst, 10.0 * std::log10(d / e + 1e-30));
            }
            metric("missing_mark_residual_db cents=" + std::to_string(static_cast<int>(c)), sr, worst);
            CHECK(worst <= -20.0);
        }
    }
}

TEST_CASE("grain_stereo_identical: identical grains on every channel", "[engine]")
{
    for (double sr : kRates)
    {
        const auto mono = sig::basicSequence(sr);
        const auto a = analyse(mono);
        AudioBuffer st = mono;
        st.channels = 2;
        st.data.push_back(mono.data[0]);
        auto out = render(st, a, constCents(500.f), {});
        REQUIRE(out.data.size() == 2);
        CHECK(bitIdentical(out.data[0], 0, out.data[1], 0, out.frames()));

        for (auto& s : st.data[1])
            s *= 0.5f;
        out = render(st, a, constCents(500.f), {});
        double worst = 0.0;
        for (size_t i = 0; i < out.frames(); ++i)
            worst = std::max(worst, std::abs(static_cast<double>(out.data[1][i]) - 0.5 * out.data[0][i]));
        metric("stereo_half_max_err", sr, worst);
        CHECK(worst <= 1e-6);
    }
}

TEST_CASE("grain_identity_timemap_length: identity maps keep the length and timing", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = sig::basicSequence(sr);
        const auto a = analyse(in);
        const auto n = static_cast<int64_t>(in.frames());
        GrainEngine eng(sr);
        for (float c : {0.f, 500.f})
        {
            CHECK(eng.outputLength(in, a.segs, constCents(c), {}) == n);
            CHECK(eng.outputLength(in, a.segs, constCents(c), TimeMap{{{0, 0}, {n, n}}}) == n);
        }
        // Every segment boundary stays put: the rigid burst is still at its source position.
        const auto out = render(in, a, constCents(500.f), TimeMap{{{0, 0}, {n, n}}});
        for (const auto& s : a.segs)
            if (s.cls == SegmentClass::Unvoiced)
            {
                const auto [s0, s1] = rigidCore(a.segs, static_cast<size_t>(&s - a.segs.data()), sr);
                CHECK(bitIdentical(out.data[0], static_cast<size_t>(s0), in.data[0], static_cast<size_t>(s0), static_cast<size_t>(s1 - s0)));
            }
    }
}

TEST_CASE("grain_stretch_1_25_pitch_unchanged: 1.25x stretch keeps pitch and scales length", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = sig::vowel(220.0, kFormants, 0.8, sr);
        const auto a = analyse(in);
        const auto n = static_cast<int64_t>(in.frames());
        const auto tm = stretch(n, 1.25);
        GrainEngine eng(sr);
        const double period = sr / 220.0;
        const auto len = eng.outputLength(in, a.segs, {}, tm);
        metric("stretch_len_err_periods", sr, (static_cast<double>(len) - 1.25 * static_cast<double>(n)) / period);
        CHECK(std::abs(static_cast<double>(len) - 1.25 * static_cast<double>(n)) <= period);
        const auto out = render(in, a, {}, tm);
        // Audible extent (|y| > 1% of peak) scales by 1.25 too.
        const auto extentEnd = [](const std::vector<float>& x) {
            float pk = 0.f;
            for (float v : x)
                pk = std::max(pk, std::abs(v));
            size_t e = x.size();
            while (e > 0 && std::abs(x[e - 1]) <= 0.01f * pk)
                --e;
            return static_cast<double>(e);
        };
        const double endErr = (extentEnd(out.data[0]) - 1.25 * extentEnd(in.data[0])) / period;
        metric("stretch_extent_err_periods", sr, endErr);
        CHECK(std::abs(endErr) <= 1.0);
        const double c = cents(medianHz(out, 0.1, 0.9), 220.0);
        metric("stretch_pitch_err_cents", sr, c);
        CHECK(std::abs(c) <= 5.0);
    }
}

TEST_CASE("grain_consonant_moved_rigidly: under a 1.25x stretch the burst is copied and moved", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = sig::basicSequence(sr);
        const auto a = analyse(in);
        const auto n = static_cast<int64_t>(in.frames());
        const auto tm = stretch(n, 1.25);
        const auto out = render(in, a, {}, tm);
        int checked = 0;
        for (size_t i = 0; i < a.segs.size(); ++i)
        {
            if (a.segs[i].cls != SegmentClass::Unvoiced)
                continue;
            // The rigid region containing the burst (maximal non-shiftable run) moves by its start.
            size_t r = i;
            while (r > 0 && !shiftable(a.segs[r - 1].cls))
                --r;
            const int64_t off = tm.outAt(a.segs[r].start) - a.segs[r].start;
            const auto [s0, s1] = rigidCore(a.segs, i, sr);
            CHECK(std::abs(static_cast<double>(off) - 0.25 * static_cast<double>(a.segs[r].start)) <= 1.0);
            REQUIRE(static_cast<int64_t>(out.frames()) >= s1 + off);
            CHECK(s1 - s0 > static_cast<int64_t>(0.1 * sr));
            CHECK(bitIdentical(out.data[0], static_cast<size_t>(s0 + off), in.data[0], static_cast<size_t>(s0), static_cast<size_t>(s1 - s0)));
            ++checked;
        }
        CHECK(checked >= 1);
    }
}

TEST_CASE("grain_subrange_equals_whole: any output sub-range is bit-identical to a whole render", "[engine]")
{
    for (double sr : kRates)
    {
        AudioBuffer in = sig::basicSequence(sr);
        in.channels = 2;
        in.data.push_back(in.data[0]);
        for (auto& s : in.data[1])
            s *= -0.7f;
        const auto a = analyse(in);
        const auto n = static_cast<int64_t>(in.frames());
        const PitchMap pm{{{n / 4, -200.f}, {n / 2, 450.f}, {3 * n / 4, 120.f}}};
        const TimeMap tm{{{0, 0}, {n / 3, n / 3 + n / 10}, {2 * n / 3, 2 * n / 3}, {n, n + n / 20}}};
        GrainEngine eng(sr);
        const auto len = eng.outputLength(in, a.segs, pm, tm);
        AudioBuffer whole;
        eng.process(in, a.pm, a.segs, pm, tm, whole, 0, len);
        const int64_t starts[] = {0, 1, 777, len / 5, len / 3 + 17, len / 2, len - 3000, len - 1};
        const int64_t sizes[] = {1, 63, 512, 4097};
        for (int64_t s0 : starts)
            for (int64_t sz : sizes)
            {
                const int64_t e0 = std::min(len, s0 + sz);
                AudioBuffer part;
                eng.process(in, a.pm, a.segs, pm, tm, part, s0, e0);
                for (size_t c = 0; c < 2; ++c)
                    CHECK(bitIdentical(part.data[c], 0, whole.data[c], static_cast<size_t>(s0), static_cast<size_t>(e0 - s0)));
            }
    }
}

TEST_CASE("grain_isolated_creak_rule: isolated creak follows the nearest voiced note within 300 ms", "[engine]")
{
    // Hand-built analysis: Silence | Creak (pulse train) | Silence gap | Voiced | Silence. The PitchMap
    // is 0 over the creak and +500 c over the vowel, so the creak moves only because of the ruling.
    for (double sr : kRates)
    {
        for (double gapSec : {0.2, 0.4})
        {
            const auto creak = sig::pulses(45.0, 0.2, sr, {1.0});
            const auto vow = sig::vowel(220.0, kFormants, 0.3, sr);
            const auto in = sig::concat({sig::silence(0.3, sr), creak, sig::silence(gapSec, sr), vow, sig::silence(0.3, sr)});
            const auto at = [&](double sec) { return static_cast<int64_t>(std::llround(sec * sr)); };
            const int64_t c0 = at(0.3), c1 = c0 + static_cast<int64_t>(creak.frames());
            const int64_t v0 = c1 + at(gapSec), v1 = v0 + static_cast<int64_t>(vow.frames());
            Analysis a;
            a.segs = {{0, c0, SegmentClass::Silence, 1.f},
                      {c0, c1, SegmentClass::Creak, 1.f},
                      {c1, v0, SegmentClass::Silence, 1.f},
                      {v0, v1, SegmentClass::Voiced, 1.f},
                      {v1, static_cast<int64_t>(in.frames()), SegmentClass::Silence, 1.f}};
            for (double p : sig::pulsesPulsePositions(45.0, 0.2, sr))
                a.pm.marks.push_back(c0 + static_cast<int64_t>(std::llround(p)));
            for (double p : sig::vowelPulsePositions(220.0, 0.3, sr))
                a.pm.marks.push_back(v0 + static_cast<int64_t>(std::llround(p)));
            const PitchMap pm{{{c1, 0.f}, {v0, 500.f}}};
            const auto out = render(in, a, pm, {});
            REQUIRE(out.frames() == in.frames());
            const bool same = bitIdentical(out.data[0], static_cast<size_t>(c0), in.data[0], static_cast<size_t>(c0),
                                           static_cast<size_t>(c1 - c0));
            if (gapSec < 0.3)
            {
                CHECK_FALSE(same); // within 300 ms: shifted with the vowel's +500 c...
                const double c = cents(pulseRateHz(out.data[0], sr, c0 + at(0.03), c1 - at(0.03)), 45.0);
                metric("isolated_creak_shift_cents (target 500)", sr, c);
                CHECK(std::abs(c - 500.0) <= 10.0); // ...and its pulse rate really moved by +500 c
            }
            else
                CHECK(same); // beyond 300 ms: left alone
        }
    }
}

TEST_CASE("grain_no_marks_fallback: a shiftable region without marks is time-stretched only", "[engine]")
{
    // A Voiced region with < 2 marks cannot be pitch-shifted; it is rendered on a fixed 5 ms grid at
    // ratio 1, so it can still follow the TimeMap without inventing a pitch.
    for (double sr : kRates)
    {
        const auto in = sig::basicSequence(sr);
        auto a = analyse(in);
        a.pm.marks.clear();
        const auto n = static_cast<int64_t>(in.frames());
        const auto out = render(in, a, constCents(500.f), stretch(n, 1.1));
        bool finite = true;
        for (float v : out.data[0])
            finite = finite && std::isfinite(v) && std::abs(v) < 2.f;
        CHECK(finite);
        CHECK(std::abs(cents(medianHz(out, 0.42, 0.62), 220.0)) <= 5.0);
    }
}

TEST_CASE("grain_level_preserved: steady voiced RMS within 0.5 dB of the input at every semitone", "[engine]")
{
    for (double sr : kRates)
    {
        for (double f0 : {200.0, 220.0})
        {
            const auto in = padded(sig::vowel(f0, kFormants, 0.8, sr));
            const auto a = analyse(in);
            const double ref = rmsOver(in.data[0], sr, kPad + 0.1, kPad + 0.7);
            double worst = 0.0;
            for (int st = -12; st <= 12; ++st)
            {
                const auto out = render(in, a, constCents(100.f * static_cast<float>(st)), {});
                const double d = 20.0 * std::log10(rmsOver(out.data[0], sr, kPad + 0.1, kPad + 0.7) / ref);
                metric("level_db f0=" + std::to_string(static_cast<int>(f0)) + " st=" + std::to_string(st), sr, d);
                worst = std::max(worst, std::abs(d));
                CHECK(std::abs(d) <= 0.5);
            }
            metric("level_worst_abs_db f0=" + std::to_string(static_cast<int>(f0)), sr, worst);
        }
        // Combined with a 1.25x stretch (unpadded vowel: the whole output is the stretched vowel).
        const auto in = sig::vowel(220.0, kFormants, 0.8, sr);
        const auto a = analyse(in);
        const auto n = static_cast<int64_t>(in.frames());
        const auto out = render(in, a, constCents(500.f), stretch(n, 1.25));
        const double d = 20.0 * std::log10(rmsOver(out.data[0], sr, 0.15, 0.85) / rmsOver(in.data[0], sr, 0.1, 0.7));
        metric("level_db stretch1.25 st=5", sr, d);
        CHECK(std::abs(d) <= 0.5);
    }
}

TEST_CASE("grain_bypass_keeps_timemap_offsets: a zero-pitch segment still follows a changing TimeMap", "[engine]")
{
    for (double sr : kRates)
    {
        const auto in = sig::concat({sig::silence(0.3, sr), sig::vowel(220.0, kFormants, 0.5, sr), sig::silence(0.3, sr)});
        const auto a = analyse(in);
        const auto n = static_cast<int64_t>(in.frames());
        size_t vi = 0;
        for (size_t i = 0; i < a.segs.size(); ++i)
            if (a.segs[i].cls == SegmentClass::Voiced)
                vi = i;
        REQUIRE(a.segs[vi].cls == SegmentClass::Voiced);
        REQUIRE(vi + 1 < a.segs.size());
        const int64_t s1 = a.segs[vi].start, s2 = a.segs[vi].end, D = static_cast<int64_t>(0.05 * sr);
        const TimeMap tm{{{0, 0}, {s1 / 2, s1 / 2}, {s1, s1 + D}, {n, n + D}}};
        GrainEngine eng(sr);
        AudioBuffer prev;
        for (float c : {0.f, 1.f})
        {
            const PitchMap pm = c == 0.f ? PitchMap{} : constCents(c);
            CHECK(eng.outputLength(in, a.segs, pm, tm) == tm.outAt(n));
            const auto out = render(in, a, pm, tm);
            // The trailing silence is rigid and lands at outAt(s2) (minus its crossfade zone).
            const auto [t0, t1] = rigidCore(a.segs, vi + 1, sr);
            const int64_t off = tm.outAt(s2) - s2;
            CHECK(off == D);
            CHECK(bitIdentical(out.data[0], static_cast<size_t>(t0 + off), in.data[0], static_cast<size_t>(t0), static_cast<size_t>(t1 - t0)));
            // The voiced segment ends where the TimeMap puts its end: its energy is gone by then and
            // present just before (same timing at 0 c and +1 c).
            CHECK(rmsOver(out.data[0], sr, static_cast<double>(s2 + D - static_cast<int64_t>(0.03 * sr)) / sr,
                          static_cast<double>(s2 + D - static_cast<int64_t>(0.01 * sr)) / sr) > 0.05);
            if (c != 0.f)
                CHECK(prev.frames() == out.frames());
            prev = out;
        }
    }
}

TEST_CASE("grain_attached_creak_follows_note: creak next to a voiced note takes the note's shift", "[engine]")
{
    // Hand-built analysis: Silence | Voiced vowel | Creak (45 Hz pulses) | Silence, with a note-bounded
    // PitchMap: +300 c over the vowel, back to 0 right after it. The attached creak must move with the
    // note (+300 c), not read the map's 0 at its own time.
    for (double sr : kRates)
    {
        const auto vow = sig::vowel(150.0, kFormants, 0.4, sr);
        const auto creak = sig::pulses(45.0, 0.6, sr, {1.0});
        const auto in = sig::concat({sig::silence(0.3, sr), vow, creak, sig::silence(0.3, sr)});
        const auto at = [&](double sec) { return static_cast<int64_t>(std::llround(sec * sr)); };
        const int64_t v0 = at(0.3), v1 = v0 + static_cast<int64_t>(vow.frames()), c1 = v1 + static_cast<int64_t>(creak.frames());
        Analysis a;
        a.segs = {{0, v0, SegmentClass::Silence, 1.f},
                  {v0, v1, SegmentClass::Voiced, 1.f},
                  {v1, c1, SegmentClass::Creak, 1.f},
                  {c1, static_cast<int64_t>(in.frames()), SegmentClass::Silence, 1.f}};
        for (double p : sig::vowelPulsePositions(150.0, 0.4, sr))
            a.pm.marks.push_back(v0 + static_cast<int64_t>(std::llround(p)));
        for (double p : sig::pulsesPulsePositions(45.0, 0.6, sr))
            if (v1 + static_cast<int64_t>(std::llround(p)) > a.pm.marks.back())
                a.pm.marks.push_back(v1 + static_cast<int64_t>(std::llround(p)));
        const PitchMap pm{{{v0 - 1, 0.f}, {v0, 300.f}, {v1 - 1, 300.f}, {v1, 0.f}}};
        const auto out = render(in, a, pm, {});
        const double c = cents(pulseRateHz(out.data[0], sr, v1 + at(0.05), c1 - at(0.05)), 45.0);
        metric("attached_creak_shift_cents (target 300)", sr, c);
        CHECK(std::abs(c - 300.0) <= 10.0);
    }
}

TEST_CASE("grain_no_clicks_vs_ideal: boundary HF energy matches an ideal-shift reference", "[engine]")
{
    // The ideal reference is basicSequence rebuilt with the vowels synthesised at the shifted pitch
    // (scaled to the render's vowel level). At every boundary the loudest 2 ms > 2 kHz window around
    // the join must be within +3 dB of the reference's. At vowel<->silence joins the brief's literal
    // windowed-mean criterion (vs the mean of the surrounding 20 ms) is also checked: it must hold
    // whenever the ideal reference itself meets it, else be no worse than the reference + 3 dB.
    for (double sr : kRates)
    {
        const auto in = sig::basicSequence(sr);
        const auto a = analyse(in);
        for (float c : {-700.f, -300.f, 300.f, 700.f})
        {
            const double f = 220.0 * std::pow(2.0, c / 1200.0);
            auto ideal = sig::concat({sig::silence(0.3, sr), sig::vowel(f, kFormants, 0.5, sr), sig::noiseBurst(0.15, sr, 0.3, 1u, 4000.0),
                                      sig::vowel(f, kFormants, 0.5, sr), sig::silence(0.3, sr)});
            const auto out = render(in, a, constCents(c), {});
            const double g = rmsOver(out.data[0], sr, 0.4, 0.7) / rmsOver(ideal.data[0], sr, 0.4, 0.7);
            for (size_t i = 0; i < ideal.frames(); ++i)
                if (i < static_cast<size_t>(0.8 * sr) || i >= static_cast<size_t>(0.95 * sr)) // vowels and silence only
                    ideal.data[0][i] = static_cast<float>(ideal.data[0][i] * g);
            const auto ho = highpass(out.data[0], sr, 2000.0), hr = highpass(ideal.data[0], sr, 2000.0);
            double worstRel = -1e9, worstMean = -1e9, worstMeanRef = -1e9;
            for (size_t i = 1; i < a.segs.size(); ++i)
            {
                const int64_t b = a.segs[i].start;
                worstRel = std::max(worstRel, 10.0 * std::log10((boundaryHfEnergy(ho, sr, b) + 1e-14) / (boundaryHfEnergy(hr, sr, b) + 1e-14)));
                const bool silenceJoin = a.segs[i].cls == SegmentClass::Silence || a.segs[i - 1].cls == SegmentClass::Silence;
                if (!silenceJoin)
                    continue;
                const double mo = clickMeanRefDb(ho, sr, b), mr = clickMeanRefDb(hr, sr, b);
                worstMean = std::max(worstMean, mo);
                worstMeanRef = std::max(worstMeanRef, mr);
                CHECK(mo <= std::max(3.0, mr + 3.0));
            }
            const std::string tag = " cents=" + std::to_string(static_cast<int>(c));
            metric("click_vs_ideal_db" + tag, sr, worstRel);
            metric("click_meanref_silence_db" + tag, sr, worstMean);
            metric("click_meanref_silence_ideal_db" + tag, sr, worstMeanRef);
            CHECK(worstRel <= 3.0);
        }
    }
}
