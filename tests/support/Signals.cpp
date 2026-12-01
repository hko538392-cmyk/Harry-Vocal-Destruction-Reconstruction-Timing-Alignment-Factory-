#include "Signals.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace hvda::signals
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kVowelSeed = 12345u;
constexpr uint32_t kPulsesSeed = 54321u;

size_t nFrames(double sec, double sr) { return static_cast<size_t>(std::llround(sec * sr)); }

AudioBuffer makeMono(size_t frames, double sr)
{
    AudioBuffer b;
    b.sampleRate = sr;
    b.channels = 1;
    b.data.assign(1, std::vector<float>(frames, 0.0f));
    return b;
}

float peakOf(const std::vector<float>& v)
{
    float p = 0.0f;
    for (float s : v)
        p = std::max(p, std::fabs(s));
    return p;
}

void normalizeTo(std::vector<float>& v, float target)
{
    const float p = peakOf(v);
    if (p <= 0.0f)
        return;
    const float g = target / p;
    for (float& s : v)
        s *= g;
}

/// xorshift32: tiny, deterministic, platform independent.
struct Rng
{
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed ? seed : 0x9E3779B9u) {}
    uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    /// Uniform in [-1, 1).
    double uni() { return static_cast<double>(next()) / 2147483648.0 - 1.0; }
};

/// Pulse positions (fractional samples) at f0 with per-period jitter; calls fn(position, index).
/// Adds amp * band-limited impulse (Hann-windowed sinc, 16 taps) centred at fractional position pos.
void addImpulse(std::vector<float>& x, double pos, double amp)
{
    constexpr int kHalf = 8;
    const long c = static_cast<long>(std::floor(pos));
    const double frac = pos - static_cast<double>(c);
    for (int k = -kHalf + 1; k <= kHalf; ++k)
    {
        const long idx = c + k;
        if (idx < 0 || idx >= static_cast<long>(x.size()))
            continue;
        const double d = static_cast<double>(k) - frac; // distance from the pulse centre, |d| < kHalf
        const double sinc = std::fabs(d) < 1e-12 ? 1.0 : std::sin(kPi * d) / (kPi * d);
        const double win = 0.5 * (1.0 + std::cos(kPi * d / kHalf));
        x[static_cast<size_t>(idx)] += static_cast<float>(amp * sinc * win);
    }
}

template <class Fn>
void forEachPulse(double f0, size_t frames, double sr, double jitterPct, uint32_t seed, Fn fn)
{
    Rng rng(seed);
    const double period = sr / f0;
    double pos = 0.0;
    size_t idx = 0;
    while (pos < static_cast<double>(frames))
    {
        fn(pos, idx++);
        pos += period * (1.0 + (jitterPct / 100.0) * rng.uni());
    }
}
} // namespace

AudioBuffer sine(double f, double sec, double sr, double amp)
{
    auto b = makeMono(nFrames(sec, sr), sr);
    for (size_t i = 0; i < b.data[0].size(); ++i)
        b.data[0][i] = static_cast<float>(amp * std::sin(2.0 * kPi * f * static_cast<double>(i) / sr));
    return b;
}

AudioBuffer glide(double f0, double f1, double sec, double sr, double amp)
{
    auto b = makeMono(nFrames(sec, sr), sr);
    const double n = static_cast<double>(b.data[0].size());
    const double k = std::log(f1 / f0);
    double phase = 0.0;
    for (size_t i = 0; i < b.data[0].size(); ++i)
    {
        b.data[0][i] = static_cast<float>(amp * std::sin(phase));
        phase += 2.0 * kPi * f0 * std::exp(k * static_cast<double>(i) / n) / sr;
    }
    return b;
}

AudioBuffer vibrato(double f, double depthCents, double rateHz, double sec, double sr, double amp)
{
    auto b = makeMono(nFrames(sec, sr), sr);
    double phase = 0.0;
    for (size_t i = 0; i < b.data[0].size(); ++i)
    {
        const double t = static_cast<double>(i) / sr;
        b.data[0][i] = static_cast<float>(amp * std::sin(phase));
        const double cents = depthCents * std::sin(2.0 * kPi * rateHz * t);
        phase += 2.0 * kPi * f * std::pow(2.0, cents / 1200.0) / sr;
    }
    return b;
}

AudioBuffer noiseBurst(double sec, double sr, double amp, uint32_t seed, double highpassHz)
{
    auto b = makeMono(nFrames(sec, sr), sr);
    Rng rng(seed);
    for (auto& s : b.data[0])
        s = static_cast<float>(amp * rng.uni());
    if (highpassHz > 0.0)
    {
        // RBJ 2nd-order Butterworth highpass.
        const double w0 = 2.0 * kPi * highpassHz / sr;
        const double alpha = std::sin(w0) / (2.0 * 0.70710678118654752);
        const double cw = std::cos(w0);
        const double a0 = 1.0 + alpha;
        const double b0 = (1.0 + cw) / 2.0 / a0, b1 = -(1.0 + cw) / a0, b2 = b0;
        const double a1 = -2.0 * cw / a0, a2 = (1.0 - alpha) / a0;
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& s : b.data[0])
        {
            const double x = s;
            const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            s = static_cast<float>(y);
        }
    }
    return b;
}

AudioBuffer silence(double sec, double sr) { return makeMono(nFrames(sec, sr), sr); }

AudioBuffer vowel(double f0, std::array<double, 3> formants, double sec, double sr, double jitterPct, uint32_t seed)
{
    auto b = makeMono(nFrames(sec, sr), sr);
    auto& x = b.data[0];
    forEachPulse(f0, x.size(), sr, jitterPct, seed ? seed : kVowelSeed, [&](double p, size_t) { addImpulse(x, p, 1.0); });

    const double bw[3] = {80.0, 100.0, 120.0};
    for (int r = 0; r < 3; ++r)
    {
        const double rad = std::exp(-kPi * bw[r] / sr);
        const double a1 = 2.0 * rad * std::cos(2.0 * kPi * formants[static_cast<size_t>(r)] / sr);
        const double a2 = -rad * rad;
        double y1 = 0.0, y2 = 0.0;
        for (auto& s : x)
        {
            const double y = static_cast<double>(s) + a1 * y1 + a2 * y2;
            y2 = y1;
            y1 = y;
            s = static_cast<float>(y);
        }
    }
    normalizeTo(x, 0.5f);
    return b;
}

namespace
{
std::vector<double> pulsePositions(double f0, double sec, double sr, double jitterPct, uint32_t seed)
{
    std::vector<double> out;
    forEachPulse(f0, nFrames(sec, sr), sr, jitterPct, seed, [&](double p, size_t) { out.push_back(p); });
    return out;
}
} // namespace

std::vector<double> vowelPulsePositions(double f0, double sec, double sr, double jitterPct, uint32_t seed)
{
    return pulsePositions(f0, sec, sr, jitterPct, seed ? seed : kVowelSeed);
}

std::vector<double> pulsesPulsePositions(double f0, double sec, double sr, double jitterPct)
{
    return pulsePositions(f0, sec, sr, jitterPct, kPulsesSeed);
}

AudioBuffer pulses(double f0, double sec, double sr, const std::vector<double>& ampPattern, double jitterPct)
{
    if (ampPattern.empty())
        throw std::invalid_argument("pulses: ampPattern must not be empty");
    auto b = makeMono(nFrames(sec, sr), sr);
    auto& x = b.data[0];
    forEachPulse(f0, x.size(), sr, jitterPct, kPulsesSeed,
                 [&](double p, size_t i) { addImpulse(x, p, ampPattern[i % ampPattern.size()]); });
    return b;
}

AudioBuffer fry(double sec, double sr, const FryOptions& opt)
{
    auto b = makeMono(nFrames(sec, sr), sr);
    auto& x = b.data[0];
    Rng shimmer(opt.seed * 2654435761u + 1u);
    forEachPulse(opt.meanHz, x.size(), sr, opt.jitterPct, opt.seed,
                 [&](double p, size_t) { addImpulse(x, p, 1.0 + (opt.shimmerPct / 100.0) * shimmer.uni()); });
    if (opt.formantFiltered)
    {
        const double formants[3] = {700.0, 1200.0, 2600.0};
        const double bw[3] = {80.0, 100.0, 120.0};
        for (int r = 0; r < 3; ++r)
        {
            const double rad = std::exp(-kPi * bw[r] / sr);
            const double a1 = 2.0 * rad * std::cos(2.0 * kPi * formants[r] / sr);
            const double a2 = -rad * rad;
            double y1 = 0.0, y2 = 0.0;
            for (auto& s : x)
            {
                const double y = static_cast<double>(s) + a1 * y1 + a2 * y2;
                y2 = y1;
                y1 = y;
                s = static_cast<float>(y);
            }
        }
    }
    if (opt.aspirationDb > -150.0)
    {
        double e = 0.0;
        for (float s : x)
            e += static_cast<double>(s) * s;
        const double rms = std::sqrt(e / static_cast<double>(std::max<size_t>(1, x.size())));
        const double amp = rms * std::pow(10.0, opt.aspirationDb / 20.0) * std::sqrt(3.0); // uniform noise
        Rng noise(opt.seed ^ 0xA5A5A5A5u);
        for (auto& s : x)
            s += static_cast<float>(amp * noise.uni());
    }
    normalizeTo(x, static_cast<float>(opt.peak));
    return b;
}

AudioBuffer harmonics(double f0, int from, int to, double sec, double sr)
{
    auto b = makeMono(nFrames(sec, sr), sr);
    auto& x = b.data[0];
    for (int h = from; h <= to; ++h)
    {
        const double f = f0 * h;
        if (f >= sr / 2.0)
            break;
        for (size_t i = 0; i < x.size(); ++i)
            x[i] += static_cast<float>(std::sin(2.0 * kPi * f * static_cast<double>(i) / sr));
    }
    normalizeTo(x, 0.5f);
    return b;
}

AudioBuffer concat(std::initializer_list<AudioBuffer> parts)
{
    if (parts.size() == 0)
        return AudioBuffer{};
    AudioBuffer out;
    out.sampleRate = parts.begin()->sampleRate;
    out.channels = parts.begin()->channels;
    out.data.assign(static_cast<size_t>(out.channels), {});
    for (const auto& p : parts)
    {
        if (p.channels != out.channels || p.sampleRate != out.sampleRate)
            throw std::invalid_argument("concat: mismatched channels or sample rate");
        for (size_t c = 0; c < out.data.size(); ++c)
            out.data[c].insert(out.data[c].end(), p.data[c].begin(), p.data[c].end());
    }
    return out;
}

AudioBuffer withDcAndRumble(const AudioBuffer& buf, double dc, double rumbleHz, double rumbleDb)
{
    AudioBuffer out = buf;
    float peak = 0.0f;
    for (const auto& ch : buf.data)
        peak = std::max(peak, peakOf(ch));
    const double amp = static_cast<double>(peak) * std::pow(10.0, rumbleDb / 20.0);
    for (auto& ch : out.data)
        for (size_t i = 0; i < ch.size(); ++i)
            ch[i] += static_cast<float>(dc + amp * std::sin(2.0 * kPi * rumbleHz * static_cast<double>(i) / buf.sampleRate));
    return out;
}

AudioBuffer basicSequence(double sr)
{
    const std::array<double, 3> f = {700.0, 1200.0, 2600.0};
    return concat({silence(0.3, sr), vowel(220.0, f, 0.5, sr), noiseBurst(0.15, sr, 0.3, 1u, 4000.0),
                   vowel(220.0, f, 0.5, sr), silence(0.3, sr)});
}
} // namespace hvda::signals
