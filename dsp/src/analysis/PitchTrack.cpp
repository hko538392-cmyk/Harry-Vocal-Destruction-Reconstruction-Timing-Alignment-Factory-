#include <hvda/analysis/PitchTrack.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <memory>
#include <stdexcept>

namespace hvda
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

// --- Tuning (named constants; costs are in "nats-like" units, lower is better) -------------------
constexpr int kMaxCandidates = 8;           ///< CMND dips kept per frame (after penalties)
constexpr double kCandidateCeiling = 1.0;   ///< dips with CMND above this are ignored
constexpr double kDipWeight = 20.0;         ///< emission cost per unit CMND
/// Cost for a lag that is an integer multiple of a good (sub-threshold) dip: kDipWeight *
/// kJitterThresholdCap, so a multiple never beats a sub-threshold dip on emission alone. With period
/// jitter the 2T dip can read far lower than a still sub-threshold T dip (alternating long/short periods:
/// measured 0.03 vs 0.50 at 110 Hz, 3 % jitter); the old 4.0 let such stretches go an octave low.
constexpr double kSubOctavePenalty = 12.0;
constexpr double kSubOctaveTolCents = 50.0; ///< "integer multiple" tolerance
constexpr double kJumpWeightPer100c = 2.0;  ///< transition cost per 100 cents (octave jump = 24)
constexpr double kJumpCapCents = 2400.0;    ///< jumps larger than this cost the same
constexpr double kVoicingSwitchCost = 4.0;  ///< voiced <-> unvoiced transition
/// Jitter-tolerant voicing threshold. Period jitter is a fixed fraction of the period, so its timing
/// misalignment, and the CMND it causes at the formant frequencies, grows with the period: measured
/// true-period CMND at 3 % jitter (synthetic vowel, F1 700 Hz) p95 0.12 at 220 Hz, 0.25 at 150 Hz,
/// 0.44 at 110 Hz (single frames to 0.68), against voicingThreshold 0.15. The threshold at a lag is
/// voicingThreshold * (lag / kJitterRefLagSec)^2 (never below voicingThreshold), capped at
/// kJitterThresholdCap (0.75 lets an 82 Hz F1-700 vowel with 3 % jitter stay >= 90 % voiced). The cap
/// is not what keeps noise out (white / highpassed noise reaches CMND 0.71): the aligned-periodicity
/// evidence below is.
constexpr double kJitterRefLagSec = 0.004;
/// The allowance only applies to a dip that is periodic once each period is aligned on its own:
/// alignedPeriodicity >= 1 - kJitterEvidenceFraction * voicingThreshold (0.925 at the default), i.e.
/// stricter than the strict threshold's own periodicity. Jitter only misaligns periods (synthetic
/// jittered vowels read ~0.95-0.99); noise, breath, or a 100/120 Hz mains hum 5-10 dB under a breath
/// stay near their periodic energy fraction (a hum 6 dB above the in-band noise reads ~0.8-0.85, hence
/// the margin; at 1 - voicingThreshold the hum case still voiced at 96 kHz). Alignment search
/// +/- kJitterAlignFrac of the lag (period jitter reaches 2-3 %), chunks of half a period.
constexpr double kJitterAlignFrac = 0.04;
constexpr double kJitterChunksPerPeriod = 2.0;
constexpr double kJitterEvidenceFraction = 0.5;
constexpr double kJitterThresholdCap = 0.75;
/// No allowance below kJitterMinHz: sub-60 Hz phonation is fry, recognised by the segmenter from its
/// pulses (and 30-45 % fry jitter is far beyond the 2-3 % this allowance is for).
constexpr double kJitterMinHz = 60.0;
/// A dip at 2..kDivisorMaxMultiple times the lag of an equal-or-better dip is that dip's sub-harmonic
/// and inherits its (stricter) threshold, so a long-lag threshold never voices a decaying vowel's or a
/// consonant's sub-harmonic dip. Larger multiples are left alone: formant-ringing dips (F1 at 5-8 f0 for
/// low voices) would coincide with the true period.
constexpr double kDivisorMaxMultiple = 4.0;
constexpr double kSilenceMeanSquare = 1e-12; ///< frames below -120 dB RMS have no candidates
constexpr double kPrerollSec = 0.05;        ///< filter pre-roll before each frame's window
/// Analysis lowpass (4th-order Butterworth). The difference function is sampled at integer lags; with
/// energy up to Nyquist a half-sample period misalignment decorrelates the signal (sinc(0.5)) and
/// inflates CMND dips at fractional periods. Band-limiting makes integer-lag sampling accurate and
/// the tracker's behaviour independent of the sample rate.
/// (Measured: the 200 Hz dip of a {1, 0.6} period-doubled pulse train reads CMND 0.337 at 44.1 kHz
/// unfiltered vs 0.124 with this lowpass at 44.1/48/96 kHz.)
constexpr double kLowpassHz = 4000.0;

// --- Radix-2 complex FFT (double, deterministic, preplanned) ------------------------------------
class Fft
{
public:
    explicit Fft(int size) : n_(size), rev_(static_cast<size_t>(size)), tw_(static_cast<size_t>(size / 2))
    {
        int bits = 0;
        while ((1 << bits) < n_)
            ++bits;
        for (int i = 0; i < n_; ++i)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                r |= ((i >> b) & 1) << (bits - 1 - b);
            rev_[static_cast<size_t>(i)] = r;
        }
        for (int k = 0; k < n_ / 2; ++k)
            tw_[static_cast<size_t>(k)] = std::polar(1.0, -2.0 * kPi * k / n_);
    }

    /// In place. inverse = true computes the unscaled inverse transform.
    void run(std::complex<double>* x, bool inverse) const
    {
        for (int i = 0; i < n_; ++i)
        {
            const int r = rev_[static_cast<size_t>(i)];
            if (r > i)
                std::swap(x[i], x[r]);
        }
        for (int len = 2; len <= n_; len <<= 1)
        {
            const int half = len / 2, step = n_ / len;
            for (int s = 0; s < n_; s += len)
                for (int k = 0; k < half; ++k)
                {
                    std::complex<double> w = tw_[static_cast<size_t>(k * step)];
                    if (inverse)
                        w = std::conj(w);
                    const std::complex<double> a = x[s + k];
                    const std::complex<double> b = x[s + k + half] * w;
                    x[s + k] = a + b;
                    x[s + k + half] = a - b;
                }
        }
    }

    int size() const { return n_; }

private:
    int n_;
    std::vector<int> rev_;
    std::vector<std::complex<double>> tw_;
};

/// RBJ highpass biquad (direct form I, double).
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;

    static Biquad highpass(double fc, double q, double sr)
    {
        const double w0 = 2.0 * kPi * fc / sr;
        const double alpha = std::sin(w0) / (2.0 * q);
        const double cw = std::cos(w0);
        const double a0 = 1.0 + alpha;
        Biquad f;
        f.b0 = (1.0 + cw) / 2.0 / a0;
        f.b1 = -(1.0 + cw) / a0;
        f.b2 = f.b0;
        f.a1 = -2.0 * cw / a0;
        f.a2 = (1.0 - alpha) / a0;
        return f;
    }

    static Biquad lowpass(double fc, double q, double sr)
    {
        const double w0 = 2.0 * kPi * fc / sr;
        const double alpha = std::sin(w0) / (2.0 * q);
        const double cw = std::cos(w0);
        const double a0 = 1.0 + alpha;
        Biquad f;
        f.b0 = (1.0 - cw) / 2.0 / a0;
        f.b1 = (1.0 - cw) / a0;
        f.b2 = f.b0;
        f.a1 = -2.0 * cw / a0;
        f.a2 = (1.0 - alpha) / a0;
        return f;
    }
};

struct Candidate
{
    float hz = 0.0f;
    float cmnd = 1.0f;
    float threshold = 0.0f; ///< voicing threshold at this candidate's lag
    double cost = 0.0; ///< emission cost
};

/// Per-call analysis state; all scratch is allocated once here (no per-frame allocation).
class Analyzer
{
public:
    Analyzer(const float* mono, size_t n, double sr, const PitchTrackerConfig& cfg)
        : x_(mono), n_(static_cast<int64_t>(n)), sr_(sr), cfg_(cfg)
    {
        minLag_ = std::max(2, static_cast<int>(std::floor(sr / cfg.maxHz)));
        maxLag_ = std::max(minLag_ + 2, static_cast<int>(std::ceil(sr / cfg.minHz)));
        segLen_ = 2 * maxLag_;
        preroll_ = static_cast<int>(std::lround(kPrerollSec * sr));
        int fftSize = 1;
        while (fftSize < segLen_ + maxLag_ + 1)
            fftSize <<= 1;
        fft_ = std::make_unique<Fft>(fftSize);
        buf_.resize(static_cast<size_t>(fftSize));
        segA_.resize(static_cast<size_t>(segLen_));
        segB_.resize(static_cast<size_t>(segLen_));
        prefix_.resize(static_cast<size_t>(segLen_) + 1);
        dn_.resize(static_cast<size_t>(maxLag_) + 2);
        cmnd_.resize(static_cast<size_t>(maxLag_) + 2);
        dips_.reserve(static_cast<size_t>(maxLag_));
        good_.reserve(static_cast<size_t>(maxLag_));
        // 4th-order Butterworth highpass at minHz, then 4th-order Butterworth lowpass at kLowpassHz.
        hp_[0] = Biquad::highpass(cfg.minHz, 0.54119610014619698, sr);
        hp_[1] = Biquad::highpass(cfg.minHz, 1.30656296487637652, sr);
        stages_ = 2;
        if (kLowpassHz < 0.45 * sr)
        {
            hp_[2] = Biquad::lowpass(kLowpassHz, 0.54119610014619698, sr);
            hp_[3] = Biquad::lowpass(kLowpassHz, 1.30656296487637652, sr);
            stages_ = 4;
        }
    }

    /// Samples a frame at local centre `centre` needs: [centre - halfSpanLeft, centre + halfSpanRight).
    int64_t spanLeft() const { return maxLag_ + preroll_; }
    int64_t spanRight() const { return maxLag_; }

    /// Analyses two frames (one FFT pair); either pointer may be null. Writes up to kMaxCandidates
    /// candidates per frame, sorted by cost, and returns the counts through countA / countB.
    void analysePair(int64_t centreA, Candidate* outA, int& countA, int64_t centreB, Candidate* outB, int& countB)
    {
        const int lenA = outA ? filterSegment(centreA, segA_) : 0;
        const int lenB = outB ? filterSegment(centreB, segB_) : 0;
        const bool liveA = lenA > 0, liveB = lenB > 0;
        countA = countB = 0;
        if (!liveA && !liveB)
            return;
        const int N = fft_->size();
        for (int i = 0; i < N; ++i)
            buf_[static_cast<size_t>(i)] = {i < lenA ? segA_[static_cast<size_t>(i)] : 0.0,
                                            i < lenB ? segB_[static_cast<size_t>(i)] : 0.0};
        fft_->run(buf_.data(), false);
        // Split the packed spectrum into |A|^2 and |B|^2 and repack as |A|^2 + i|B|^2: the inverse
        // transform then yields both (real) autocorrelations at once.
        for (int k = 0; k <= N / 2; ++k)
        {
            const int m = (N - k) & (N - 1);
            const std::complex<double> xk = buf_[static_cast<size_t>(k)];
            const std::complex<double> xm = std::conj(buf_[static_cast<size_t>(m)]);
            const std::complex<double> a = 0.5 * (xk + xm);
            const std::complex<double> b = std::complex<double>(0.0, -0.5) * (xk - xm);
            const double pa = std::norm(a), pb = std::norm(b);
            buf_[static_cast<size_t>(k)] = {pa, pb};
            buf_[static_cast<size_t>(m)] = {pa, pb};
        }
        fft_->run(buf_.data(), true);
        const double scale = 1.0 / N;
        if (liveA)
            countA = candidatesFrom(segA_, lenA, true, scale, outA);
        if (liveB)
            countB = candidatesFrom(segB_, lenB, false, scale, outB);
    }

private:
    double sample(int64_t i) const { return i >= 0 && i < n_ ? static_cast<double>(x_[i]) : 0.0; }

    /// Highpasses [centre - maxLag - preroll, centre + maxLag) from zero state and keeps the part of
    /// the window [centre - maxLag, centre + maxLag) that lies inside the source ([0, n): beyond it
    /// there is no data, which is not the same as silence), packed from seg[0]. Returns that length,
    /// or 0 when it is too short to analyse or effectively silent.
    int filterSegment(int64_t centre, std::vector<double>& seg) const
    {
        const int64_t segStart = std::max<int64_t>(centre - maxLag_, 0);
        const int64_t segEnd = std::min<int64_t>(centre + maxLag_, n_);
        const int len = static_cast<int>(std::max<int64_t>(0, segEnd - segStart));
        if (len / 2 < minLag_ + 2)
            return 0;
        const int64_t start = centre - maxLag_ - preroll_;
        double s[4][4] = {}; // x1 x2 y1 y2 per stage
        double energy = 0.0;
        for (int64_t i = start; i < segEnd; ++i)
        {
            double v = sample(i);
            for (int st = 0; st < stages_; ++st)
            {
                const Biquad& f = hp_[st];
                double* z = s[st];
                const double y = f.b0 * v + f.b1 * z[0] + f.b2 * z[1] - f.a1 * z[2] - f.a2 * z[3];
                z[1] = z[0];
                z[0] = v;
                z[3] = z[2];
                z[2] = y;
                v = y;
            }
            if (i >= segStart)
            {
                seg[static_cast<size_t>(i - segStart)] = v;
                energy += v * v;
            }
        }
        return energy / len > kSilenceMeanSquare ? len : 0;
    }

    /// CMND over the overlap-normalised difference function, then candidate dips with costs.
    int candidatesFrom(const std::vector<double>& seg, int len, bool realPart, double scale, Candidate* out)
    {
        // Lags up to half the (possibly edge-clipped) window, so every lag has >= len/2 terms.
        const int lagMax = std::min(maxLag_, len / 2);
        prefix_[0] = 0.0;
        for (int i = 0; i < len; ++i)
            prefix_[static_cast<size_t>(i) + 1] = prefix_[static_cast<size_t>(i)] + seg[static_cast<size_t>(i)] * seg[static_cast<size_t>(i)];
        const double total = prefix_[static_cast<size_t>(len)];
        double running = 0.0;
        cmnd_[0] = 1.0;
        dn_[0] = 0.0;
        for (int tau = 1; tau <= lagMax + 1; ++tau)
        {
            const std::complex<double> c = buf_[static_cast<size_t>(tau)];
            const double r = (realPart ? c.real() : c.imag()) * scale;
            // d(tau) = sum_{j < L - tau} (x[j] - x[j + tau])^2 over the full segment, so every lag is
            // centred on the frame; normalised by the number of terms.
            const double d = std::max(0.0, prefix_[static_cast<size_t>(len - tau)] + (total - prefix_[static_cast<size_t>(tau)]) - 2.0 * r);
            const double dn = d / static_cast<double>(len - tau);
            dn_[static_cast<size_t>(tau)] = dn;
            running += dn;
            cmnd_[static_cast<size_t>(tau)] = running > 0.0 ? dn * tau / running : 1.0;
        }

        // Local minima of the CMND in [minLag, maxLag].
        dips_.clear();
        for (int tau = std::max(minLag_, 2); tau <= lagMax; ++tau)
        {
            const double a = cmnd_[static_cast<size_t>(tau) - 1], b = cmnd_[static_cast<size_t>(tau)], c = cmnd_[static_cast<size_t>(tau) + 1];
            if (!(b < a && b <= c) || b >= kCandidateCeiling)
                continue;
            // Lag from a parabola through the raw (overlap-normalised) difference, value from a
            // parabola through the CMND.
            const double da = dn_[static_cast<size_t>(tau) - 1], db = dn_[static_cast<size_t>(tau)], dc = dn_[static_cast<size_t>(tau) + 1];
            const double den = da - 2.0 * db + dc;
            double shift = den > 0.0 ? 0.5 * (da - dc) / den : 0.0;
            shift = std::clamp(shift, -0.5, 0.5);
            const double cden = a - 2.0 * b + c;
            double cshift = cden > 0.0 ? 0.5 * (a - c) / cden : 0.0;
            cshift = std::clamp(cshift, -0.5, 0.5);
            const double value = std::max(0.0, b - 0.25 * (a - c) * cshift);
            dips_.push_back({tau + shift, value, 0.0});
        }

        // Voicing threshold per dip: its lag's (jitter-tolerant) threshold, but a dip at a small integer
        // multiple of an equal-or-better dip is that dip's sub-harmonic, not evidence of a long jittered
        // period, and inherits its (stricter) threshold.
        for (size_t i = 0; i < dips_.size(); ++i)
        {
            Dip& d = dips_[i];
            d.threshold = thresholdAt(d.lag);
            if (d.value >= cfg_.voicingThreshold && d.value < d.threshold &&
                alignedPeriodicity(seg, len, d.lag) < 1.0 - kJitterEvidenceFraction * cfg_.voicingThreshold)
                d.threshold = cfg_.voicingThreshold; // aperiodic for another reason than jitter
            for (size_t k = 0; k < i; ++k) // dips_ is ascending in lag
            {
                const Dip& g = dips_[k];
                const double ratio = d.lag / g.lag;
                const double m = std::round(ratio);
                if (m >= 2.0 && m <= kDivisorMaxMultiple && g.value <= d.value &&
                    std::fabs(1200.0 * std::log2(ratio / m)) < kSubOctaveTolCents)
                    d.threshold = std::min(d.threshold, g.threshold);
            }
        }

        // Dips below their voicing threshold mark their integer multiples as suspected sub-octaves.
        good_.clear();
        for (const auto& d : dips_)
            if (d.value < d.threshold)
                good_.push_back(d.lag);

        int count = 0;
        for (const auto& d : dips_)
        {
            bool subOctave = false;
            for (double g : good_)
            {
                if (g >= d.lag)
                    break; // good_ is ascending in lag
                const double ratio = d.lag / g;
                const double m = std::round(ratio);
                if (m >= 2.0 && std::fabs(1200.0 * std::log2(ratio / m)) < kSubOctaveTolCents)
                {
                    subOctave = true;
                    break;
                }
            }
            Candidate cand;
            cand.hz = static_cast<float>(sr_ / d.lag);
            cand.cmnd = static_cast<float>(d.value);
            cand.threshold = static_cast<float>(d.threshold);
            cand.cost = kDipWeight * d.value + (subOctave ? kSubOctavePenalty : 0.0);
            // Keep the kMaxCandidates cheapest, sorted by cost (insertion; ties keep the smaller lag).
            int pos = count;
            while (pos > 0 && out[pos - 1].cost > cand.cost)
                --pos;
            if (pos >= kMaxCandidates)
                continue;
            const int last = std::min(count, kMaxCandidates - 1);
            for (int i = last; i > pos; --i)
                out[i] = out[i - 1];
            out[pos] = cand;
            count = std::min(count + 1, kMaxCandidates);
        }
        return count;
    }

    /// Periodicity of the frame at `lag` with each period aligned on its own: the comparisons x[i] vs
    /// x[i + l] are split into chunks of about half a period, each aligned at its best normalised
    /// correlation over l within kJitterAlignFrac of `lag`, and the chunks' sums pooled. Period jitter
    /// only misaligns periods, so a jittered voice reads near 1; noise, or a hum under noise, stays
    /// near its periodic energy fraction. (Energy weighting is safe here: the window is the frame's
    /// own 2 / minHz of audio.) No allocation.
    double alignedPeriodicity(const std::vector<double>& seg, int len, double lag) const
    {
        const int lo = std::max(1, static_cast<int>(std::floor(lag * (1.0 - kJitterAlignFrac))));
        const int hi = static_cast<int>(std::ceil(lag * (1.0 + kJitterAlignFrac)));
        const int usable = len - hi;
        const int chunkLen = std::max(1, static_cast<int>(std::lround(lag / kJitterChunksPerPeriod)));
        const int chunks = usable / chunkLen;
        if (chunks < 1)
            return 0.0;
        // Coarse-to-fine over l in steps well below a quarter cycle of the analysis lowpass edge, so a
        // chunk's correlation peak cannot be stepped over.
        const int step = std::max(1, static_cast<int>(std::floor(sr_ / (4.0 * kLowpassHz))));
        // The sums are taken every `stride` samples: the input is band-limited to kLowpassHz, so a
        // >= 2.5 x kLowpassHz sampling of the products estimates the same correlations at a fraction
        // of the cost.
        const int stride = std::max(1, static_cast<int>(std::floor(sr_ / (2.5 * kLowpassHz))));
        double pxy = 0.0, pxx = 0.0, pyy = 0.0;
        for (int k = 0; k < chunks; ++k)
        {
            const int i0 = k * chunkLen, i1 = i0 + chunkLen;
            double best = -2.0, bxy = 0.0, bxx = 0.0, byy = 0.0;
            int bestL = lo;
            auto tryLag = [&](int l) {
                double xy = 0.0, xx = 0.0, yy = 0.0;
                for (int i = i0; i < i1; i += stride)
                {
                    const double a = seg[static_cast<size_t>(i)], b = seg[static_cast<size_t>(i + l)];
                    xy += a * b;
                    xx += a * a;
                    yy += b * b;
                }
                const double den = std::sqrt(xx * yy);
                const double r = den > 0.0 ? xy / den : 0.0;
                if (r > best)
                {
                    best = r;
                    bestL = l;
                    bxy = xy;
                    bxx = xx;
                    byy = yy;
                }
            };
            for (int l = lo; l <= hi; l += step)
                tryLag(l);
            const int c = bestL;
            for (int l = std::max(lo, c - step + 1); l <= std::min(hi, c + step - 1); ++l)
                if (l != c)
                    tryLag(l);
            pxy += bxy;
            pxx += bxx;
            pyy += byy;
        }
        const double den = std::sqrt(pxx * pyy);
        return den > 0.0 ? pxy / den : 0.0;
    }

    /// Jitter-tolerant voicing threshold at a lag (see kJitterRefLagSec, kJitterMinHz).
    double thresholdAt(double lag) const
    {
        const double vt = cfg_.voicingThreshold;
        const double r = lag / (kJitterRefLagSec * sr_);
        const double full = std::max(vt, std::min(kJitterThresholdCap, vt * r * r));
        return sr_ / lag >= kJitterMinHz ? full : vt;
    }

    struct Dip
    {
        double lag;
        double value;
        double threshold;
    };

    const float* x_;
    int64_t n_;
    double sr_;
    PitchTrackerConfig cfg_;
    int minLag_ = 0, maxLag_ = 0, segLen_ = 0, preroll_ = 0;
    std::unique_ptr<Fft> fft_;
    std::vector<std::complex<double>> buf_;
    std::vector<double> segA_, segB_, prefix_, dn_, cmnd_;
    std::vector<Dip> dips_;
    std::vector<double> good_;
    Biquad hp_[4]; ///< filter chain: 2 highpass + (optionally) 2 lowpass biquads
    int stages_ = 2;
};

double transitionCost(float hzFrom, float hzTo)
{
    const double c = std::fabs(1200.0 * std::log2(static_cast<double>(hzTo) / static_cast<double>(hzFrom)));
    return kJumpWeightPer100c * std::min(c, kJumpCapCents) / 100.0;
}
} // namespace

float PitchTrack::hzAt(int64_t samplePos) const
{
    if (frames.empty() || hop <= 0)
        return 0.0f;
    const int64_t first = frames.front().samplePos;
    if (samplePos <= first)
        return frames.front().voiced ? frames.front().hz : 0.0f;
    const auto i = static_cast<size_t>((samplePos - first) / hop);
    if (i + 1 >= frames.size())
        return frames.back().voiced ? frames.back().hz : 0.0f;
    const PitchFrame& a = frames[i];
    const PitchFrame& b = frames[i + 1];
    const double t = static_cast<double>(samplePos - a.samplePos) / static_cast<double>(b.samplePos - a.samplePos);
    if (a.voiced && b.voiced)
        return static_cast<float>(static_cast<double>(a.hz) * std::pow(static_cast<double>(b.hz) / a.hz, t));
    const PitchFrame& nearer = t < 0.5 ? a : b;
    return nearer.voiced ? nearer.hz : 0.0f;
}

PitchTrack trackPitch(const float* mono, size_t n, double sr, const PitchTrackerConfig& cfg, int64_t startSample,
                      int64_t rangeStart, int64_t rangeEnd)
{
    if (!(sr > 0.0) || !(cfg.minHz > 0.0f) || !(cfg.maxHz > cfg.minHz) || cfg.warmupHops < 0)
        throw std::invalid_argument("trackPitch: invalid sample rate or config");
    PitchTrack track;
    track.sampleRate = sr;
    track.hop = cfg.hopSamples > 0 ? cfg.hopSamples : std::max(1, static_cast<int>(std::lround(0.005 * sr)));
    const int64_t hop = track.hop;
    if (startSample % hop != 0)
        throw std::invalid_argument("trackPitch: startSample must be a multiple of the hop");

    const int64_t len = static_cast<int64_t>(n);
    if (rangeEnd < 0 || rangeEnd > len)
        rangeEnd = len;
    rangeStart = std::clamp<int64_t>(rangeStart, 0, len);
    if (rangeStart >= rangeEnd || mono == nullptr)
        return track;

    // Local frame indices j (centre j * hop) of the requested range.
    const int64_t jFirst = (rangeStart + hop - 1) / hop;
    const int64_t jLast = (rangeEnd - 1) / hop; // inclusive
    if (jFirst > jLast)
        return track;

    Analyzer an(mono, n, sr, cfg);

    // Warm-up frames: inside the source and with their whole read span inside the warm-up margin.
    const int64_t margin = static_cast<int64_t>(cfg.warmupHops) * hop;
    const int64_t readStart = std::max<int64_t>(0, rangeStart - margin);
    const int64_t readEnd = std::min<int64_t>(len, rangeEnd + margin);
    const int64_t lastSourceFrame = (len - 1) / hop;
    int64_t jStart = jFirst;
    while (jStart > 0 && jFirst - jStart < cfg.warmupHops &&
           std::max<int64_t>(0, (jStart - 1) * hop - an.spanLeft()) >= readStart)
        --jStart;
    int64_t jEnd = jLast;
    while (jEnd < lastSourceFrame && jEnd - jLast < cfg.warmupHops &&
           std::min<int64_t>(len, (jEnd + 1) * hop + an.spanRight()) <= readEnd)
        ++jEnd;

    // Candidates per frame. Frames are paired on even global frame indices so each frame's FFT
    // partner (and therefore its exact floating-point result) does not depend on the call's range.
    const auto frameCount = static_cast<size_t>(jEnd - jStart + 1);
    std::vector<Candidate> cands(frameCount * kMaxCandidates);
    std::vector<int> counts(frameCount, 0);
    const int64_t gOffset = startSample / hop; // global index = local index + gOffset
    for (int64_t j = jStart; j <= jEnd;)
    {
        const bool evenGlobal = ((j + gOffset) % 2 + 2) % 2 == 0;
        const int64_t ja = evenGlobal ? j : j - 1; // even partner
        const int64_t jb = ja + 1;
        auto slot = [&](int64_t jj) -> Candidate* {
            return jj >= jStart && jj <= jEnd ? &cands[static_cast<size_t>(jj - jStart) * kMaxCandidates] : nullptr;
        };
        int ca = 0, cb = 0;
        // The out-of-range partner is still analysed (and discarded) so the FFT input is identical.
        Candidate scratchA[kMaxCandidates], scratchB[kMaxCandidates];
        Candidate* outA = slot(ja) ? slot(ja) : scratchA;
        Candidate* outB = slot(jb) ? slot(jb) : scratchB;
        an.analysePair(ja * hop, outA, ca, jb * hop, outB, cb);
        if (slot(ja))
            counts[static_cast<size_t>(ja - jStart)] = ca;
        if (slot(jb))
            counts[static_cast<size_t>(jb - jStart)] = cb;
        j = jb + 1;
    }

    // Viterbi. States per frame: K = kMaxCandidates voiced candidates, an unvoiced twin of each
    // candidate (unvoiced, but remembering that candidate's pitch, as in pYIN: a pitch change across
    // a short unvoiced stretch costs the same jump as a voiced one, so the path cannot dodge an octave
    // jump by passing through "unvoiced"), and a plain unvoiced state for frames with no candidates
    // (silence: pitch memory resets).
    constexpr int K = kMaxCandidates;
    constexpr int S = 2 * K + 1;
    constexpr int kPlain = 2 * K;
    constexpr double kInf = std::numeric_limits<double>::infinity();
    const double unvoicedCost = kDipWeight * cfg.voicingThreshold;
    // Unvoiced emission: the cheapest candidate's cost plus kDipWeight times the largest (threshold -
    // CMND) margin over the frame's candidates. Voicing is therefore decided by whether some candidate
    // lies below its own lag's threshold (Viterbi hysteresis aside), independently of which candidate
    // the path picks; with one threshold for all lags this equals the old constant
    // kDipWeight * voicingThreshold.
    auto unvoicedCostOf = [&](const Candidate* c, int cnt) {
        if (cnt == 0)
            return unvoicedCost;
        double margin = -kInf;
        for (int k = 0; k < cnt; ++k)
            margin = std::max(margin, static_cast<double>(c[k].threshold) - static_cast<double>(c[k].cmnd));
        return c[0].cost + kDipWeight * margin;
    };
    auto exists = [](int s, int cnt) { return s == kPlain ? cnt == 0 : (s % K) < cnt; };
    std::vector<double> cost(S, kInf), next(S, kInf);
    std::vector<int8_t> back(frameCount * S, -1);
    for (size_t f = 0; f < frameCount; ++f)
    {
        const Candidate* c = &cands[f * K];
        const int cnt = counts[f];
        const double unvoicedEmit = unvoicedCostOf(c, cnt);
        std::fill(next.begin(), next.end(), kInf);
        for (int s = 0; s < S; ++s)
        {
            if (!exists(s, cnt))
                continue;
            const bool voiced = s < K;
            const double emit = voiced ? c[s].cost : (s == kPlain ? unvoicedCost : unvoicedEmit);
            if (f == 0)
            {
                next[s] = emit;
                continue;
            }
            const Candidate* pc = &cands[(f - 1) * K];
            double best = kInf;
            int arg = -1;
            for (int p = 0; p < S; ++p)
            {
                if (cost[p] == kInf)
                    continue;
                const bool pv = p < K;
                double t = pv != voiced ? kVoicingSwitchCost : 0.0;
                if (p != kPlain && s != kPlain)
                    t += transitionCost(pc[p % K].hz, c[s % K].hz);
                const double v = cost[p] + t;
                if (v < best)
                {
                    best = v;
                    arg = p;
                }
            }
            next[s] = best + emit;
            back[f * S + s] = static_cast<int8_t>(arg);
        }
        std::swap(cost, next);
    }
    int state = static_cast<int>(std::min_element(cost.begin(), cost.end()) - cost.begin());

    std::vector<int8_t> path(frameCount);
    for (size_t f = frameCount; f-- > 0;)
    {
        path[f] = static_cast<int8_t>(state);
        if (f > 0)
            state = back[f * S + state];
    }

    track.frames.reserve(static_cast<size_t>(jLast - jFirst + 1));
    for (int64_t j = jFirst; j <= jLast; ++j)
    {
        const auto f = static_cast<size_t>(j - jStart);
        const Candidate* c = &cands[f * kMaxCandidates];
        PitchFrame out;
        out.samplePos = startSample + j * hop;
        const int s = path[f];
        if (s < kMaxCandidates)
        {
            out.voiced = true;
            out.hz = c[s].hz;
            out.confidence = std::clamp(1.0f - c[s].cmnd, 0.0f, 1.0f);
        }
        else if (counts[f] > 0)
        {
            out.hz = c[0].hz; // cheapest rejected candidate
            out.confidence = std::clamp(1.0f - c[0].cmnd, 0.0f, 1.0f);
        }
        track.frames.push_back(out);
    }
    return track;
}
} // namespace hvda
