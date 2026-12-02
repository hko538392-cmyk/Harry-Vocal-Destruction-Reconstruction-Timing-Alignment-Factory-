#include <hvda/engine/Formant.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace hvda
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kLn10Over20 = 0.11512925464970228; // dB -> natural log of magnitude
constexpr double kMaxGainDb = 24.0;      ///< correction clamp, either way
constexpr double kCrossfadeSec = 0.005;  ///< into / out of each corrected run, inside the run
constexpr double kTeStopDb = 2.0;        ///< true envelope: stop when no bin sits this far above it
constexpr int kTeMaxIter = 80;
constexpr double kFloorDb = -120.0;      ///< log-spectrum floor relative to the frame's peak bin
constexpr double kOrderMinHz = 60.0;     ///< f0 used for the order never drops below this (fry)
/// f0 for a run with no voiced track frame at all: conservatively high (order 60 at 48 kHz), so a wrong
/// guess over-smooths the envelope instead of resolving harmonics into a comb filter.
constexpr double kFallbackHz = 400.0;

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

bool zeroEverywhere(const PitchMap& m)
{
    return std::all_of(m.cents.begin(), m.cents.end(), [](const auto& k) { return k.second == 0.0f; });
}

/// Cepstral order for f0: sr / (2 f0) (Roebel & Rodet's optimum for the true envelope: the
/// envelope follows the harmonic peaks without resolving them), clamped to [8, maxOrder].
int orderFor(double sr, double hz, int maxOrder)
{
    const int o = static_cast<int>(std::floor(sr / (2.0 * std::max(hz, kOrderMinHz))));
    return std::clamp(o, 8, maxOrder);
}

/// f0 at `pos` inside the run [ra, rb): track.hzAt(pos) when voiced there; otherwise the f0 of the
/// voiced track frame inside the run nearest to pos (onsets the tracker has not yet voiced, mid-vowel
/// dropouts); kFallbackHz when the run has no voiced frame.
double runF0(const PitchTrack& track, int64_t pos, int64_t ra, int64_t rb)
{
    const double hz = track.hzAt(pos);
    if (hz > 0.0)
        return hz;
    if (track.frames.empty() || track.hop <= 0)
        return kFallbackHz;
    const int64_t first = track.frames.front().samplePos, nf = static_cast<int64_t>(track.frames.size());
    const auto idx = [&](int64_t p) { return std::clamp((p - first) / track.hop, int64_t{0}, nf - 1); };
    const int64_t lo = idx(ra), hi = idx(rb - 1), c = std::clamp(idx(pos), lo, hi);
    const auto ok = [&](int64_t i) {
        const PitchFrame& f = track.frames[static_cast<size_t>(i)];
        return f.voiced && f.hz > 0.0f && f.samplePos >= ra && f.samplePos < rb;
    };
    for (int64_t d = 0; c - d >= lo || c + d <= hi; ++d)
    {
        if (c - d >= lo && ok(c - d))
            return track.frames[static_cast<size_t>(c - d)].hz;
        if (c + d <= hi && ok(c + d))
            return track.frames[static_cast<size_t>(c + d)].hz;
    }
    return kFallbackHz;
}
} // namespace

FormantCorrector::FormantCorrector(double sr, int fftSize) : sr_(sr), n_(fftSize), win_(fftSize / 2), hop_(fftSize / 8)
{
    if (fftSize < 256 || (fftSize & (fftSize - 1)) != 0)
        throw std::invalid_argument("FormantCorrector: fftSize must be a power of two >= 256");
    if (!(sr > 0.0))
        throw std::invalid_argument("FormantCorrector: sample rate must be positive");
    window_.resize(static_cast<size_t>(win_));
    for (int j = 0; j < win_; ++j) // periodic Hann: Hann^2 at 75% overlap sums to a constant
        window_[static_cast<size_t>(j)] = 0.5 - 0.5 * std::cos(2.0 * kPi * j / win_);
    twiddles_.resize(static_cast<size_t>(n_ / 2));
    for (int k = 0; k < n_ / 2; ++k)
        twiddles_[static_cast<size_t>(k)] = std::polar(1.0, -2.0 * kPi * k / n_);
    bitrev_.resize(static_cast<size_t>(n_));
    int bits = 0;
    while ((1 << bits) < n_)
        ++bits;
    for (int i = 0; i < n_; ++i)
    {
        int r = 0;
        for (int b = 0; b < bits; ++b)
            r |= ((i >> b) & 1) << (bits - 1 - b);
        bitrev_[static_cast<size_t>(i)] = r;
    }
}

namespace
{
/// In-place radix-2 FFT of size tw.size() * 2 (inverse: conjugate twiddles, unscaled).
void fft(std::complex<double>* a, const std::vector<std::complex<double>>& tw, const std::vector<int>& rev, bool inverse)
{
    const size_t n = rev.size();
    for (size_t i = 0; i < n; ++i)
    {
        const auto j = static_cast<size_t>(rev[i]);
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1)
    {
        const size_t half = len / 2, step = n / len;
        for (size_t i = 0; i < n; i += len)
            for (size_t k = 0; k < half; ++k)
            {
                const auto w = inverse ? std::conj(tw[k * step]) : tw[k * step];
                const auto v = a[i + k + half] * w;
                a[i + k + half] = a[i + k] - v;
                a[i + k] += v;
            }
    }
}
} // namespace

void FormantCorrector::apply(const AudioBuffer& original, AudioBuffer& shifted, const PitchTrack& track,
                             const PitchMap& shift, const std::vector<Segment>& segments,
                             const PitchMap& formantSemis) const
{
    if (original.sampleRate != shifted.sampleRate || original.channels != shifted.channels ||
        original.data.size() != shifted.data.size() || original.frames() != shifted.frames())
        throw std::invalid_argument("FormantCorrector: original and shifted must share rate, channels and length "
                                    "(no time stretch)");
    if (zeroEverywhere(shift) && zeroEverywhere(formantSemis))
        return; // identity: bypass exactly

    const auto len = static_cast<int64_t>(shifted.frames());
    const size_t nch = shifted.data.size();
    if (len == 0 || nch == 0)
        return;

    // Maximal runs of Voiced/Creak segments, clipped to the buffer.
    std::vector<std::pair<int64_t, int64_t>> runs;
    for (const auto& s : segments)
    {
        if (!shiftable(s.cls))
            continue;
        const int64_t a = std::max<int64_t>(0, s.start), b = std::min(len, s.end);
        if (a >= b)
            continue;
        if (!runs.empty() && runs.back().second == a)
            runs.back().second = b;
        else
            runs.emplace_back(a, b);
    }
    if (runs.empty())
        return;

    // Per-call buffers (no allocation inside the frame loop).
    const size_t N = static_cast<size_t>(n_), H = N / 2, W = static_cast<size_t>(win_);
    const auto halfWin = static_cast<int64_t>(win_ / 2);
    const auto padOff = static_cast<int64_t>((n_ - win_) / 2); // frame sits centred in the FFT buffer
    const double inv = 1.0 / static_cast<double>(N);
    std::vector<std::complex<double>> z(N), cep(N), y(N);
    std::vector<double> a0o(H + 1), a0s(H + 1), ao(H + 1), as(H + 1), vo(H + 1), vs(H + 1), gain(H + 1), magS(H + 1);
    std::vector<std::vector<double>> acc(nch, std::vector<double>(static_cast<size_t>(len), 0.0));
    std::vector<double> wsum(static_cast<size_t>(len), 0.0);
    const double invCh = 1.0 / static_cast<double>(nch);
    const auto mid = [&](const AudioBuffer& buf, int64_t i) {
        double m = 0.0;
        for (size_t c = 0; c < nch; ++c)
            m += buf.data[c][static_cast<size_t>(i)];
        return m * invCh;
    };
    const int maxOrder = std::min(win_ / 2, n_ / 2 - 1);
    const double floorLn = kFloorDb * kLn10Over20, stopLn = kTeStopDb * kLn10Over20, maxLn = kMaxGainDb * kLn10Over20;

    int64_t lastFrame = INT64_MIN;
    for (const auto& [ra, rb] : runs)
    {
        // Frames whose window overlaps the run, on the global hop grid.
        const int64_t k0 = static_cast<int64_t>(std::ceil(static_cast<double>(ra - halfWin + 1) / hop_));
        const int64_t k1 = static_cast<int64_t>(std::floor(static_cast<double>(rb - 1 + halfWin) / hop_));
        for (int64_t k = std::max(k0, lastFrame + 1); k <= k1; ++k)
        {
            lastFrame = k;
            const int64_t c = k * hop_, w0 = c - halfWin;
            const int64_t probe = std::clamp(c, ra, rb - 1);
            const double f0 = runF0(track, probe, ra, rb);
            const double ratio = std::pow(2.0, shift.centsAtExact(static_cast<double>(probe)) / 1200.0);
            const double fRatio = std::pow(2.0, formantSemis.centsAtExact(static_cast<double>(probe)) / 1200.0);
            const int ordO = orderFor(sr_, f0, maxOrder), ordS = orderFor(sr_, f0 * ratio, maxOrder);

            // Spectra of the windowed mids: original in the real part, shifted in the imaginary part.
            std::fill(z.begin(), z.end(), std::complex<double>{});
            for (size_t j = 0; j < W; ++j)
            {
                const int64_t i = w0 + static_cast<int64_t>(j);
                if (i < 0 || i >= len)
                    continue;
                z[static_cast<size_t>(padOff) + j] = window_[j] * std::complex<double>(mid(original, i), mid(shifted, i));
            }
            fft(z.data(), twiddles_, bitrev_, false);
            double pkO = -1e300, pkS = -1e300;
            for (size_t b = 0; b <= H; ++b)
            {
                const auto zk = z[b], zn = std::conj(z[(N - b) % N]);
                magS[b] = std::abs((zk - zn) * std::complex<double>(0.0, -0.5));
                a0o[b] = std::log(std::abs(0.5 * (zk + zn)) + 1e-300);
                a0s[b] = std::log(magS[b] + 1e-300);
                pkO = std::max(pkO, a0o[b]);
                pkS = std::max(pkS, a0s[b]);
            }
            for (size_t b = 0; b <= H; ++b)
            {
                a0o[b] = std::max(a0o[b], pkO + floorLn);
                a0s[b] = std::max(a0s[b], pkS + floorLn);
            }
            ao = a0o;
            as = a0s;

            // True envelope of both, paired in one complex FFT (both log spectra are real and even, so
            // their cepstra and smoothed spectra separate exactly into real and imaginary parts).
            bool doneO = false, doneS = false;
            for (int it = 0; it < kTeMaxIter && !(doneO && doneS); ++it)
            {
                for (size_t b = 0; b <= H; ++b)
                {
                    cep[b] = {ao[b], as[b]};
                    if (b > 0 && b < H)
                        cep[N - b] = cep[b];
                }
                fft(cep.data(), twiddles_, bitrev_, true);
                for (size_t q = 0; q < N; ++q)
                {
                    const size_t qq = std::min(q, N - q);
                    const double re = qq <= static_cast<size_t>(ordO) ? cep[q].real() * inv : 0.0;
                    const double im = qq <= static_cast<size_t>(ordS) ? cep[q].imag() * inv : 0.0;
                    cep[q] = {re, im};
                }
                fft(cep.data(), twiddles_, bitrev_, false);
                double overO = 0.0, overS = 0.0;
                for (size_t b = 0; b <= H; ++b)
                {
                    if (!doneO)
                        vo[b] = cep[b].real();
                    if (!doneS)
                        vs[b] = cep[b].imag();
                    overO = std::max(overO, a0o[b] - vo[b]);
                    overS = std::max(overS, a0s[b] - vs[b]);
                }
                doneO = doneO || overO < stopLn;
                doneS = doneS || overS < stopLn;
                for (size_t b = 0; b <= H; ++b)
                {
                    if (!doneO)
                        ao[b] = std::max(ao[b], vo[b]);
                    if (!doneS)
                        as[b] = std::max(as[b], vs[b]);
                }
            }

            // Correction: original envelope (moved by the formant ratio) over the shifted envelope.
            for (size_t b = 0; b <= H; ++b)
            {
                const double src = std::min(static_cast<double>(b) / fRatio, static_cast<double>(H));
                const auto i0 = static_cast<size_t>(src);
                const size_t i1 = std::min(i0 + 1, H);
                const double fr = src - static_cast<double>(i0);
                const double target = (1.0 - fr) * vo[i0] + fr * vo[i1];
                gain[b] = std::exp(std::clamp(target - vs[b], -maxLn, maxLn));
            }
            // Loudness: keep the frame's energy. The envelopes are fitted to harmonic peaks, whose
            // height grows with sqrt(f0) at equal power, so their ratio alone would change the level.
            double eIn = 0.0, eOut = 0.0;
            for (size_t b = 0; b <= H; ++b)
            {
                const double wgt = (b == 0 || b == H) ? 1.0 : 2.0, p = magS[b] * magS[b] * wgt;
                eIn += p;
                eOut += p * gain[b] * gain[b];
            }
            if (eOut > 0.0 && eIn > 0.0)
            {
                const double g = std::sqrt(eIn / eOut);
                for (auto& v : gain)
                    v *= g;
            }

            // Filter every channel (two per complex FFT: a real, even gain keeps them separate).
            for (size_t c0 = 0; c0 < nch; c0 += 2)
            {
                const bool pair = c0 + 1 < nch;
                std::fill(y.begin(), y.end(), std::complex<double>{});
                for (size_t j = 0; j < W; ++j)
                {
                    const int64_t i = w0 + static_cast<int64_t>(j);
                    if (i < 0 || i >= len)
                        continue;
                    const auto ii = static_cast<size_t>(i);
                    y[static_cast<size_t>(padOff) + j] =
                        window_[j] * std::complex<double>(shifted.data[c0][ii], pair ? shifted.data[c0 + 1][ii] : 0.0);
                }
                fft(y.data(), twiddles_, bitrev_, false);
                for (size_t b = 0; b < N; ++b)
                    y[b] *= gain[std::min(b, N - b)];
                fft(y.data(), twiddles_, bitrev_, true);
                for (size_t j = 0; j < W; ++j)
                {
                    const int64_t i = w0 + static_cast<int64_t>(j);
                    if (i < 0 || i >= len)
                        continue;
                    const auto v = y[static_cast<size_t>(padOff) + j] * (inv * window_[j]);
                    acc[c0][static_cast<size_t>(i)] += v.real();
                    if (pair)
                        acc[c0 + 1][static_cast<size_t>(i)] += v.imag();
                }
            }
            for (size_t j = 0; j < W; ++j)
            {
                const int64_t i = w0 + static_cast<int64_t>(j);
                if (i >= 0 && i < len)
                    wsum[static_cast<size_t>(i)] += window_[j] * window_[j];
            }
        }
    }

    // Write back each run, crossfading from the uncorrected audio over kCrossfadeSec inside the run.
    const auto xfFull = std::max<int64_t>(1, static_cast<int64_t>(std::llround(kCrossfadeSec * sr_)));
    for (const auto& [ra, rb] : runs)
    {
        const int64_t xf = std::max<int64_t>(1, std::min(xfFull, (rb - ra) / 2));
        for (int64_t i = ra; i < rb; ++i)
        {
            const auto ii = static_cast<size_t>(i);
            const int64_t d = std::min(i - ra, rb - 1 - i);
            const double fade = d >= xf ? 1.0 : 0.5 - 0.5 * std::cos(kPi * (static_cast<double>(d) + 0.5) / static_cast<double>(xf));
            const double norm = 1.0 / wsum[ii]; // > 0: every frame covering the run was processed
            for (size_t c = 0; c < nch; ++c)
            {
                const double s = shifted.data[c][ii];
                shifted.data[c][ii] = static_cast<float>(s + fade * (acc[c][ii] * norm - s));
            }
        }
    }
}
} // namespace hvda
