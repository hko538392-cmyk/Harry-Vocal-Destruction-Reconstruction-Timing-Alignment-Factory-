#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/io/Wav.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace
{
float peakOf(const hvda::AudioBuffer& b)
{
    float p = 0.0f;
    for (const auto& ch : b.data)
        for (float s : ch)
            p = std::max(p, std::fabs(s));
    return p;
}
} // namespace

TEST_CASE("wav_roundtrip_24bit", "[io]")
{
    const auto in = hvda::signals::sine(440.0, 1.0, 48000.0);
    const auto path = std::filesystem::temp_directory_path() / "hvda_wav_roundtrip_24bit.wav";
    hvda::writeWav(path.string(), in, 24);
    const auto out = hvda::readWav(path.string());
    std::filesystem::remove(path);

    REQUIRE(out.channels == in.channels);
    REQUIRE(out.sampleRate == in.sampleRate);
    REQUIRE(out.frames() == in.frames());
    float maxDiff = 0.0f;
    for (size_t i = 0; i < in.frames(); ++i)
        maxDiff = std::max(maxDiff, std::fabs(in.data[0][i] - out.data[0][i]));
    REQUIRE(maxDiff < 2.0f / (1 << 23));
}

TEST_CASE("wav_read_missing_file_throws", "[io]")
{
    REQUIRE_THROWS_AS(hvda::readWav("/nonexistent/dir/nope.wav"), std::runtime_error);
}

TEST_CASE("signals_basic_properties", "[io][signals]")
{
    using namespace hvda::signals;
    const double sr = 44100.0;
    CHECK(sine(100.0, 0.25, sr).frames() == static_cast<size_t>(std::llround(0.25 * sr)));
    CHECK(silence(0.3, sr).frames() == static_cast<size_t>(std::llround(0.3 * sr)));
    CHECK(noiseBurst(0.1, sr, 0.3, 7).data == noiseBurst(0.1, sr, 0.3, 7).data);
    CHECK(noiseBurst(0.1, sr, 0.3, 7).data != noiseBurst(0.1, sr, 0.3, 8).data);
    const auto v = vowel(220.0, {700.0, 1200.0, 2600.0}, 0.5, sr);
    CHECK(v.frames() == static_cast<size_t>(std::llround(0.5 * sr)));
    CHECK(peakOf(v) == Catch::Approx(0.5f).margin(1e-5));
    CHECK(vowel(220.0, {700.0, 1200.0, 2600.0}, 0.5, sr, 2.0).data
          == vowel(220.0, {700.0, 1200.0, 2600.0}, 0.5, sr, 2.0).data);
    const auto seq = basicSequence(sr);
    CHECK(seq.frames() == silence(0.3, sr).frames() * 2 + v.frames() * 2 + noiseBurst(0.15, sr, 0.3, 1).frames());
}

namespace
{
// Period estimate (Hz) from the autocorrelation peak near the nominal period, parabolic interpolation.
double estimateF0(const std::vector<float>& x, double sr, double nominal)
{
    // Use a lag of K periods so interpolation error is divided by K.
    constexpr int K = 40;
    const double p0 = K * sr / nominal;
    const int lo = static_cast<int>(p0 - 0.5 * sr / nominal), hi = static_cast<int>(p0 + 0.5 * sr / nominal) + 1;
    auto ac = [&](int lag) {
        double a = 0.0;
        for (size_t i = 0; i + static_cast<size_t>(lag) < x.size(); ++i)
            a += static_cast<double>(x[i]) * x[i + static_cast<size_t>(lag)];
        return a;
    };
    int best = lo;
    double bv = -1e300;
    for (int l = lo; l <= hi; ++l)
        if (const double v = ac(l); v > bv) { bv = v; best = l; }
    const double a = ac(best - 1), b = ac(best), c = ac(best + 1);
    const double lag = best + 0.5 * (a - c) / (a - 2.0 * b + c);
    return K * sr / lag;
}
// Fractional positions of isolated band-limited impulses: local |peak| above 0.5 locates the pulse,
// then the phase of a low-frequency DFT bin over +/-8 samples gives the sub-sample position.
std::vector<double> pulsePositions(const std::vector<float>& x)
{
    constexpr double kPi = 3.14159265358979323846;
    constexpr double w = 2.0 * kPi * 0.05;
    std::vector<double> out;
    for (size_t i = 9; i + 9 < x.size(); ++i)
    {
        if (std::fabs(x[i]) < 0.5f || std::fabs(x[i]) < std::fabs(x[i - 1]) || std::fabs(x[i]) <= std::fabs(x[i + 1]))
            continue;
        double re = 0.0, im = 0.0;
        for (int k = -8; k <= 8; ++k)
        {
            re += x[static_cast<size_t>(static_cast<long>(i) + k)] * std::cos(w * k);
            im -= x[static_cast<size_t>(static_cast<long>(i) + k)] * std::sin(w * k);
        }
        out.push_back(static_cast<double>(i) - std::atan2(im, re) / w);
    }
    return out;
}
double cents(double f, double ref) { return 1200.0 * std::log2(f / ref); }
} // namespace

TEST_CASE("signals_f0_accurate_fractional_period", "[io][signals]")
{
    using namespace hvda::signals;
    for (double sr : {44100.0, 48000.0, 96000.0})
        for (double f : {220.0, 880.0})
        {
            const auto v = vowel(f, {700.0, 1200.0, 2600.0}, 1.0, sr);
            CHECK(std::fabs(cents(estimateF0(v.data[0], sr, f), f)) < 1.0);
            const auto p = pulses(f, 1.0, sr, {1.0});
            CHECK(std::fabs(cents(estimateF0(p.data[0], sr, f), f)) < 1.0);

            // Per-period spacing: every successive pulse interval must be within 1 cent of sr/f.
            const auto pos = pulsePositions(p.data[0]);
            REQUIRE(pos.size() > 10);
            double sum = 0.0, maxDev = 0.0;
            for (size_t i = 1; i < pos.size(); ++i)
            {
                const double dev = std::fabs(cents(sr / (pos[i] - pos[i - 1]), f));
                sum += dev;
                maxDev = std::max(maxDev, dev);
            }
            CHECK(sum / static_cast<double>(pos.size() - 1) < 1.0);
            CHECK(maxDev < 1.0);
        }
}

TEST_CASE("harmonics_missing_fundamental", "[io][signals]")
{
    const double sr = 48000.0;
    const auto h = hvda::signals::harmonics(150.0, 2, 8, 1.0, sr);
    auto mag = [&](double f) {
        double re = 0, im = 0;
        for (size_t i = 0; i < h.data[0].size(); ++i)
        {
            const double ph = 2.0 * 3.14159265358979323846 * f * static_cast<double>(i) / sr;
            re += h.data[0][i] * std::cos(ph);
            im += h.data[0][i] * std::sin(ph);
        }
        return std::sqrt(re * re + im * im);
    };
    CHECK(mag(150.0) < 1e-3 * mag(300.0));
}
