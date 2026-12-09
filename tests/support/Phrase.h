#pragma once

#include <hvda/io/Wav.h>

#include "Signals.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

/// Synthetic "vocal" phrases for the alignment / lead tests: syllables (vowels with a raised-cosine
/// envelope) at known onset times. Deterministic; no audio files.
namespace hvda::signals
{
struct Syllable
{
    double onset = 0.0; ///< seconds (the envelope starts here)
    double dur = 0.3;
    double f0 = 200.0;
    std::array<double, 3> formants{700.0, 1200.0, 2600.0};
};

inline std::vector<Syllable> leadPhrase(double totalSec = 20.0, uint32_t seed = 7u)
{
    std::vector<Syllable> out;
    uint32_t s = seed;
    const auto rnd = [&]() {
        s = s * 1664525u + 1013904223u;
        return static_cast<double>(s >> 8) / 16777216.0;
    };
    const double fs[] = {196.0, 220.0, 247.0, 262.0, 294.0, 330.0};
    const std::array<double, 3> vowels[] = {{700, 1200, 2600}, {350, 2200, 3000}, {500, 1000, 2500}, {300, 800, 2300}};
    double t = 0.6;
    while (t < totalSec - 0.8)
    {
        Syllable y;
        y.onset = t;
        y.dur = 0.18 + 0.35 * rnd();
        y.f0 = fs[static_cast<int>(rnd() * 5.99)];
        y.formants = vowels[static_cast<int>(rnd() * 3.99)];
        out.push_back(y);
        t += y.dur + 0.10 + 0.45 * rnd(); // irregular gaps: distinctive onset pattern
    }
    return out;
}

/// Another take of the phrase: onset' = (onset * stretch) + offsetSec + jitter (seconds, +/- jitterSec,
/// seeded). f0Scale detunes (a different singer / double). The syllable durations follow the stretch.
inline std::vector<Syllable> takeOf(const std::vector<Syllable>& lead, double offsetSec, double stretch = 1.0,
                                    double jitterSec = 0.0, double f0Scale = 1.0, uint32_t seed = 99u)
{
    std::vector<Syllable> out = lead;
    uint32_t s = seed;
    const auto rnd = [&]() {
        s = s * 1664525u + 1013904223u;
        return static_cast<double>(s >> 8) / 16777216.0 * 2.0 - 1.0;
    };
    for (auto& y : out)
    {
        y.onset = y.onset * stretch + offsetSec + jitterSec * rnd();
        y.dur *= stretch;
        y.f0 *= f0Scale;
    }
    return out;
}

inline AudioBuffer renderPhrase(const std::vector<Syllable>& syl, double totalSec, double sr, double gain = 1.0,
                                double noiseAmp = 0.0, uint32_t noiseSeed = 5u)
{
    const size_t n = static_cast<size_t>(totalSec * sr);
    AudioBuffer b;
    b.sampleRate = sr;
    b.channels = 1;
    b.data.assign(1, std::vector<float>(n, 0.0f));
    uint32_t k = 0;
    for (const auto& y : syl)
    {
        const AudioBuffer v = vowel(y.f0, y.formants, y.dur + 0.05, sr, 0.5, 1u + (k++ % 7u));
        const int64_t start = static_cast<int64_t>(y.onset * sr);
        const int64_t len = static_cast<int64_t>(v.frames());
        const double att = 0.015 * sr, rel = 0.045 * sr;
        for (int64_t i = 0; i < len; ++i)
        {
            const int64_t p = start + i;
            if (p < 0 || p >= static_cast<int64_t>(n))
                continue;
            double e = 1.0;
            if (i < att)
                e = 0.5 - 0.5 * std::cos(3.14159265358979 * static_cast<double>(i) / att);
            const double toEnd = static_cast<double>(len - i);
            if (toEnd < rel)
                e *= 0.5 - 0.5 * std::cos(3.14159265358979 * toEnd / rel);
            b.data[0][static_cast<size_t>(p)] += static_cast<float>(gain * 0.9 * e * v.data[0][static_cast<size_t>(i)]);
        }
    }
    if (noiseAmp > 0.0)
    {
        const AudioBuffer nz = noiseBurst(totalSec, sr, noiseAmp, noiseSeed);
        for (size_t i = 0; i < n && i < nz.frames(); ++i)
            b.data[0][i] += nz.data[0][i];
    }
    return b;
}
} // namespace hvda::signals
