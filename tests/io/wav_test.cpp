#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "Signals.h"

#include <hvda/io/Wav.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>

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
