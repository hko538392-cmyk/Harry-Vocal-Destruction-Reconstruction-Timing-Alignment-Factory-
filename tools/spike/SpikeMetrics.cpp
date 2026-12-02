#include "SpikeMetrics.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace hvda::spike
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    double run(double x)
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

/// BS.1770 stage 1 (high shelf, ~+4 dB above 1.7 kHz) and stage 2 (RLB high-pass), for any rate.
Biquad shelf(double fs)
{
    const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
    const double K = std::tan(kPi * f0 / fs), Vh = std::pow(10.0, G / 20.0), Vb = std::pow(Vh, 0.4996667741545416);
    const double a0 = 1.0 + K / Q + K * K;
    Biquad q;
    q.b0 = (Vh + Vb * K / Q + K * K) / a0;
    q.b1 = 2.0 * (K * K - Vh) / a0;
    q.b2 = (Vh - Vb * K / Q + K * K) / a0;
    q.a1 = 2.0 * (K * K - 1.0) / a0;
    q.a2 = (1.0 - K / Q + K * K) / a0;
    return q;
}
Biquad highpass(double fs)
{
    const double f0 = 38.13547087602444, Q = 0.5003270373238773;
    const double K = std::tan(kPi * f0 / fs);
    const double a0 = 1.0 + K / Q + K * K;
    Biquad q;
    q.b0 = 1.0; q.b1 = -2.0; q.b2 = 1.0;
    q.a1 = 2.0 * (K * K - 1.0) / a0;
    q.a2 = (1.0 - K / Q + K * K) / a0;
    return q;
}

void fft(std::vector<std::complex<double>>& a)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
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
                const auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}
} // namespace

double integratedLoudnessLufs(const AudioBuffer& b)
{
    const size_t n = b.frames();
    if (n == 0 || b.channels == 0) return -std::numeric_limits<double>::infinity();
    std::vector<std::vector<double>> sq(static_cast<size_t>(b.channels), std::vector<double>(n));
    for (int c = 0; c < b.channels; ++c)
    {
        Biquad s = shelf(b.sampleRate), h = highpass(b.sampleRate);
        for (size_t i = 0; i < n; ++i)
        {
            const double y = h.run(s.run(b.data[static_cast<size_t>(c)][i]));
            sq[static_cast<size_t>(c)][i] = y * y;
        }
    }
    const size_t blk = static_cast<size_t>(std::lround(0.4 * b.sampleRate));
    const size_t step = std::max<size_t>(1, static_cast<size_t>(std::lround(0.1 * b.sampleRate)));
    std::vector<double> z; // per-block summed mean squares
    auto block = [&](size_t a, size_t e) {
        double sum = 0;
        for (const auto& ch : sq)
        {
            double m = 0;
            for (size_t i = a; i < e; ++i) m += ch[i];
            sum += m / static_cast<double>(e - a);
        }
        z.push_back(sum);
    };
    if (n < blk) block(0, n);
    else for (size_t a = 0; a + blk <= n; a += step) block(a, a + blk);

    auto lufs = [](double v) { return -0.691 + 10.0 * std::log10(v); };
    double sum = 0; size_t cnt = 0;
    for (double v : z) if (v > 0.0 && lufs(v) > -70.0) { sum += v; ++cnt; }
    if (!cnt) return -std::numeric_limits<double>::infinity();
    const double relGate = lufs(sum / static_cast<double>(cnt)) - 10.0;
    sum = 0; cnt = 0;
    for (double v : z) if (v > 0.0 && lufs(v) > -70.0 && lufs(v) > relGate) { sum += v; ++cnt; }
    if (!cnt) return -std::numeric_limits<double>::infinity();
    return lufs(sum / static_cast<double>(cnt));
}

SibilantResult sibilantLsd(const std::vector<float>& a, const std::vector<float>& b, double sr,
                           const std::vector<Segment>& segments)
{
    constexpr size_t N = 1024, hop = 512;
    SibilantResult r;
    const size_t len = std::min(a.size(), b.size());
    const double binHz = sr / static_cast<double>(N);
    const size_t k0 = static_cast<size_t>(std::ceil(4000.0 / binHz));
    const size_t k1 = std::min<size_t>(N / 2, static_cast<size_t>(std::floor(std::min(12000.0, 0.475 * sr) / binHz)));
    if (k1 <= k0) return r;
    std::vector<double> win(N);
    for (size_t i = 0; i < N; ++i) win[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(N));

    double total = 0;
    std::vector<std::complex<double>> fa(N), fb(N);
    for (const Segment& s : segments)
    {
        if (s.cls != SegmentClass::Unvoiced) continue;
        const int64_t st = std::max<int64_t>(0, s.start), en = std::min<int64_t>(static_cast<int64_t>(len), s.end);
        for (int64_t p = st; p + static_cast<int64_t>(N) <= en; p += static_cast<int64_t>(hop))
        {
            for (size_t i = 0; i < N; ++i)
            {
                fa[i] = win[i] * a[static_cast<size_t>(p) + i];
                fb[i] = win[i] * b[static_cast<size_t>(p) + i];
            }
            fft(fa);
            fft(fb);
            double acc = 0;
            for (size_t k = k0; k <= k1; ++k)
            {
                const double d = 10.0 * std::log10((std::norm(fa[k]) + 1e-12) / (std::norm(fb[k]) + 1e-12));
                acc += d * d;
            }
            total += std::sqrt(acc / static_cast<double>(k1 - k0 + 1));
            ++r.frames;
        }
    }
    r.lsdDb = r.frames ? total / r.frames : 0.0;
    return r;
}

std::vector<RefFrame> readRefCsv(const std::string& path)
{
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open reference CSV " + path);
    std::vector<RefFrame> out;
    std::string line;
    while (std::getline(f, line))
    {
        if (line.empty() || line[0] == '#') continue;
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream ss(line);
        RefFrame r;
        if (!(ss >> r.t >> r.hz))
        {
            if (out.empty()) continue; // header
            throw std::runtime_error("bad row in reference CSV: " + line);
        }
        out.push_back(r);
    }
    if (out.empty()) throw std::runtime_error("reference CSV has no rows: " + path);
    return out;
}

TrackerErrors compareTracker(const PitchTrack& track, const std::vector<RefFrame>& ref)
{
    TrackerErrors e;
    if (track.frames.empty() || track.hop <= 0) { e.skipped = ref.size(); return e; }
    const double first = static_cast<double>(track.frames.front().samplePos);
    std::vector<double> abs;
    for (const RefFrame& r : ref)
    {
        const double idx = (r.t * track.sampleRate - first) / track.hop;
        const long long i = std::llround(idx);
        if (i < 0 || i >= static_cast<long long>(track.frames.size())) { ++e.skipped; continue; }
        ++e.refFrames;
        const PitchFrame& f = track.frames[static_cast<size_t>(i)];
        const bool tv = f.voiced && f.hz > 0.0f, rv = r.hz > 0.0;
        if (rv) ++e.refVoiced;
        if (rv && !tv) ++e.voicingMisses;
        else if (!rv && tv) ++e.voicingFalseAlarms;
        else if (rv && tv)
        {
            ++e.bothVoiced;
            const double err = 1200.0 * std::log2(static_cast<double>(f.hz) / r.hz);
            const double k = std::round(err / 1200.0);
            if (k != 0.0 && std::fabs(err - 1200.0 * k) <= 50.0)
            {
                ++e.octaveErrors;
                if (k > 0) ++e.octaveUp;
            }
            else if (std::fabs(err) > 50.0) ++e.grossErrors;
            else abs.push_back(std::fabs(err));
        }
    }
    if (!abs.empty())
    {
        std::nth_element(abs.begin(), abs.begin() + static_cast<std::ptrdiff_t>(abs.size() / 2), abs.end());
        e.medianAbsCents = abs[abs.size() / 2];
    }
    return e;
}
} // namespace hvda::spike
