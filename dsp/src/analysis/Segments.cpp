#include <hvda/analysis/Segments.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace hvda
{
namespace
{
// ---- Thresholds (one-line rationale each) ---------------------------------------------------------
/// Micro-blocks per hop: 1 ms resolution at the 5 ms default hop, fine enough for +/-10 ms boundaries.
constexpr int kMicroPerHop = 5;
/// Samples read either side of the classified frames (range frames plus kSegmentContextSec of label
/// context): covers the NACF window of a 40 Hz frame (1.25 periods = 31.25 ms) plus its 3 ms lowpass
/// pre-roll, and the 10 ms frame energy window. Label context + this + half a hop stays inside the
/// tracker's warm-up margin (warmupHops * hop + hop = 205 ms at the defaults).
constexpr double kReadContextSec = 0.040;
/// Frame energy window, micro-blocks [5j-3, 5j+7) (~10 ms): short enough to see onsets, long enough
/// to average a couple of glottal periods.
constexpr int kEnergyMicroBefore = 3, kEnergyMicroAfter = 7;
/// Activity turns on above this 10 ms RMS: well above a typical vocal-booth noise floor (-70..-60).
constexpr double kSilenceOnDb = -55.0;
/// ...and off below this (5 dB hysteresis stops chatter on decaying tails).
constexpr double kSilenceOffDb = -60.0;
/// Silent gaps shorter than this between active frames are bridged: fry pulses down to ~30 Hz leave
/// pulse-free 10 ms windows, which must not split the creak into fragments.
constexpr double kBridgeGapSec = 0.035;
/// Minimum segment length (brief).
constexpr double kMinSegmentSec = 0.020;
/// High-frequency band edge for the HF fraction: above the first three vowel formants' main energy,
/// below the bulk of sibilant energy (4-8 kHz).
constexpr double kHfCutHz = 3000.0;
/// Tracker voicing edges are re-decided within this distance: its 50 ms window blurs onsets ~25 ms.
constexpr double kBlurSec = 0.030;
/// Short-window NACF at the neighbouring period above this = periodic (vowels ~0.9, a vowel with HF
/// noise at -6 dB ~0.8, noise ~0).
constexpr double kNacfVoiced = 0.5;
/// A low-NACF stretch inside a voiced run must last this long to count as a consonant (one 5 ms frame
/// below threshold is jitter; real plosive bursts last 5-40 ms and blur over >= 2 frames).
constexpr double kMinHoleSec = 0.010;
/// NACF input lowpass: keeps glottal harmonics, drops frication (voiced fricatives stay periodic).
constexpr double kNacfLowpassHz = 3000.0;
/// Jitter-tolerant NACF (voicing re-check and gap fill). Period jitter in rough or expressive voices
/// reaches 2-3 % per period, so no single lag lines up every period of the window with the next:
/// measured on a 110 Hz vowel with 3 % jitter, NACF at the tracked lag +/-1 sample is below 0.5 in 18 %
/// of frames (down to 0.0), which carved consonant holes into a steady vowel. Instead the window's
/// comparisons are split into chunks of about half a period (at most one pulse pair each), each aligned
/// at its own best lag within this fraction of the tracked period, and the sums pooled (then >= 0.8 in
/// every frame of the same vowel). Run-edge extension keeps the single-lag NACF: noise reads higher on
/// the tolerant measure (white noise mean ~0.2 vs ~0.05, max < 0.46; still well below kNacfVoiced).
constexpr double kNacfJitterFrac = 0.04;
constexpr double kNacfChunksPerPeriod = 2.0;
/// Gaps in the tracker's voicing up to this long between voiced frames are re-checked with the
/// jitter-tolerant NACF (a strongly jittered stretch can lift the tracker's CMND over its threshold for
/// a few frames; its 50 ms window means a real consonant gap is longer or aperiodic).
constexpr double kJitterGapSec = 0.030;
/// Periodic-voice recovery (recoverPeriodic): a rejected tracker candidate (or its octave) within this
/// fraction of the running f0 is tried as well (scoops move ~3 % per 5 ms frame on fast rap)...
constexpr double kRecoverCandFrac = 0.12;
/// ...and frames quieter than Breath stay within this fraction of the run edge's f0 (mains hum at
/// 100 / 120 Hz is >= 9 % away from a 110 Hz voice).
constexpr double kRecoverQuietFrac = 0.06;
/// ...and the frame's pooled (energy-weighted) aligned NACF must reach this too: one chunk of a
/// vowel's ring-down inside a loud "h" can carry the lowest-chunk test, never the pooled one.
constexpr double kRecoverPooled = 0.7;
/// Rough-voice path: pooled aligned NACF at least this, with the tracker's rejected candidate within
/// kNacfJitterFrac of the running f0, no high-band noise (kMergeMaxHf) and Breath level or louder.
constexpr double kRecoverRoughPooled = 0.6;
constexpr double kRecoverRoughCandConf = 0.6;
/// Voice-like frames failing both tests may be bridged when a passing frame follows within this.
constexpr double kRecoverBridgeSec = 0.010;
/// Recovery reach from a run edge: well inside kSegmentContextSec, so a label in a range depends only
/// on run edges the range's context still sees (sub-range determinism, design #16).
constexpr double kRecoverReachSec = 0.060;
/// Short gaps left inside a phrase after recovery (articulation transitions where the waveform
/// changes shape within a period or two, voiced stop closures) are merged into the voice when they
/// are no longer than this (a real fricative or burst + closure between syllables lasts longer or
/// carries high-band noise)...
constexpr double kMergeGapSec = 0.060;
/// ...every frame's high-band fraction stays below this (vowels and nasals < 0.1; sibilants, breath
/// noise and bursts > 0.3)...
constexpr double kMergeMaxHf = 0.20;
/// ...and every frame is either still roughly periodic at the neighbours' f0 (pooled aligned NACF,
/// white noise reads ~0.2) or silent (below the activity threshold: a stop closure)...
constexpr double kMergeNacf = 0.5;
/// ...and no frame is louder than the louder neighbour by more than this (a burst).
constexpr double kMergeBurstDb = 3.0;
/// Quiet dips (task 6.8, design #1): a frame at least this far below the voice it would belong to (the
/// loudest tracked-voiced frame within kDipReachSec, or the run edge it is grown from) must show its
/// periodicity chunk by chunk (lowest aligned chunk >= kNacfVoiced) in the voicing re-check, the
/// run-edge extension and the short-gap merge (against the quieter neighbour), and counts as quiet in
/// recoverPeriodic (no candidate jumps, no rough-voice path,
/// no bridging, within kRecoverQuietFrac of the edge f0). The pooled and single-lag measures over a
/// 15-23 ms window are carried by the loud neighbouring periods it reaches, and a formant-coloured "h"
/// or aspiration (narrowband: few independent samples per window) reads 0.5-0.8 on them by itself:
/// short "h" 10-20 dB under 220 Hz vowels stayed tracked-voiced, frames centred 5-10 ms inside one
/// were extended or recovered, and a 45 ms "h" 7-9 dB under 110 Hz vowels was merged whole. Quieter voiced consonants (nasals) are periodic in every chunk.
constexpr double kDipDb = 6.0;
constexpr double kDipReachSec = 0.040;
/// Lowpass settling pre-roll before each NACF window (a 3 kHz 2-pole settles in well under 1 ms).
constexpr double kNacfPrerollSec = 0.003;
/// NACF window: at least 15 ms (a few periods at normal f0), at least 2.5 periods at low f0.
constexpr double kNacfMinWinSec = 0.015;
constexpr double kNacfPeriods = 2.5;
/// Creak = pulses below this rate (brief: sub-60 Hz).
constexpr double kCreakMaxHz = 60.0;
/// Pulse rates below this are not phonation (isolated clicks), so not creak.
constexpr double kCreakMinHz = 15.0;
/// A pulse is a 2 ms energy peak this many times the run's median 2 ms energy: glottal pulses in fry
/// stand >= 10 dB above the decayed inter-pulse level; white noise peaks only ~2x its median.
constexpr double kPulsePeakRatio = 10.0;
/// ...and within 13 dB of the run's strongest pulse (ignores small bumps when the median is ~0).
constexpr double kPulseRelMax = 0.05;
/// Peak picking non-maximum-suppression half-width: below half the 60 Hz period.
constexpr double kPulseNmsSec = 0.006;
/// Need at least this many pulses to call a run creak (three intervals).
constexpr int kMinCreakPulses = 4;
/// Detected pulses must account for at least this fraction of the run at the measured rate.
constexpr double kPulseCoverage = 0.5;
/// Fallback for an aperiodic run with voiced audio on both sides that fails the strict pulse test
/// (real fry is shimmery, breathy and irregular, and the strict test's 13 dB-of-the-maximum rule
/// breaks when the run starts with a blurred vowel edge). Synthetic measurements, 2 ms energies:
/// formant-filtered fry with 40 % jitter and aspiration noise 6 dB below the pulses gives median peak
/// contrast >= 9x the run median and pre-onset ratio <= 0.08; formant-coloured noise ("h", 30 seeds,
/// three vowel shapes) gives contrast <= 6.6x or pre-onset ratio >= 0.13; white noise and sibilants
/// rarely reach the peak ratio at all.
/// A fallback pulse is a local maximum (same +/-6 ms suppression) above this multiple of the median...
constexpr double kLoosePeakRatio = 4.0;
/// ...the pulses' median contrast against the run median must reach this (8.5 dB)...
constexpr double kLooseContrast = 7.0;
/// ...and their median energy kOnsetSec before the peak must be at most this fraction of the peak
/// (glottal pulses start abruptly; noise envelopes rise as slowly as they fall).
constexpr double kLooseOnsetRatio = 0.12;
constexpr double kOnsetSec = 0.003;
/// A pulse (strict and fallback test) is a glottal pulse, never frication (task 6.8, design #1): a
/// 2 ms block with at least kPulseMaxHf of its energy above kHfCutHz whose energy kOnsetSec before or
/// after is still kBurstSustain of the peak is a release burst (synthetic stops: >= 0.9 high-band and
/// flat over their 8-20 ms) and is skipped; formant-filtered fry pulses measure <= 0.1, and a bare
/// impulse (flat spectrum) is not sustained, so both stay pulses. Without it a stop's burst plus the
/// neighbouring vowels' edge pulses passed the strict test as a ~30 Hz train.
constexpr double kPulseMaxHf = 0.5;
constexpr double kBurstSustain = 0.25;
/// Fallback pulses within kOnsetSec of the run's ends may be the neighbouring voice's last or first
/// glottal pulse (sharp, loud, and their onset lies outside the run): they count for the rhythm (count,
/// rate, gaps, span) but not as evidence of pulse shape (contrast and onset medians), and at least this
/// many pulses must lie inside. Without it a voiceless stop between syllables passed as fry: the
/// silent closure (bridged into activity) pulls the run median to ~0, and the two vowels' edge pulses
/// carried the onset test for one aspiration bump between them (synthetic stops at 150 Hz, 7 of 36).
constexpr int kLooseMinInterior = 2;
/// Fallback rate window (median interval): fry runs ~20-70 Hz, and 30-45 % jitter makes the median
/// interval read up to ~85 Hz for a 70 Hz fry; a run this irregular and this slow is not a vowel. Below
/// 20 Hz the "pulses" of a short run are envelope bumps of noise rather than phonation.
constexpr double kLooseMaxHz = 90.0;
constexpr double kLooseMinHz = 20.0;
/// Pulses must fill the run: no interval longer than this many median intervals (one missed pulse
/// plus jitter), first-to-last spanning at least this fraction of the run.
constexpr double kLooseMaxGap = 2.5;
/// Fallback minimum pulse count: two intervals (a 100 ms fry at 35 Hz has only three pulses; the
/// contrast, onset, spread and rate tests carry the burden of rejecting noise).
constexpr int kLooseMinPulses = 3;
constexpr double kLooseSpan = 0.6;
/// The pulses (median peak 2 ms energy) are at most this far below the louder part of the
/// neighbouring voice: creak is part of the note, not a faint click in a pause.
constexpr double kLooseNeighbourDb = 35.0;
/// The fallback stretch between two voiced runs spans tracked-voiced fragments up to this long (a
/// shorter run is the tracker locking onto part of a fry, not the next note)...
constexpr double kFryVoicedFragmentSec = 0.030;
/// ...and silent gaps up to this long (quiet slow fry leaves pulse-free 10 ms windows; longer gaps are
/// a pause, so the stretch is not inside one note).
constexpr double kFrySilentGapSec = 0.050;
/// Fallback creak confidence scale (the strict pulse test passes with regularity as confidence).
constexpr double kLooseConfidence = 0.5;
/// Neighbour level for kLooseNeighbourDb: loudest 10 ms frame within this distance inside each side.
constexpr double kNeighbourSec = 0.030;
/// Aperiodic energy quieter than this 10 ms RMS is Breath, louder is Unvoiced: breaths sit around
/// -50..-35 dBFS, fricatives and bursts -30..-10. (Spectrally the two overlap, both are unshifted.)
constexpr double kBreathMaxDb = -35.0;
/// Breath/Unvoiced hysteresis half-width.
constexpr double kBreathHystDb = 3.0;
/// Boundary refinement: search +/- this around the frame-level boundary (> the tracker's blur).
constexpr double kRefineRadiusSec = 0.030;
/// ...fitting the two-level model over the search span plus this much context each side.
constexpr double kFitPadSec = 0.020;
/// Refinement never shrinks an aperiodic segment (task 6.8, design #1): an aperiodic|shiftable
/// boundary only moves into the shiftable side. The two-level fit has no evidence against a consonant
/// when the consonant and the voice share level and spectrum (a loud formant-coloured "h": the best
/// split wandered up to 20 ms into it) or when a third level lies inside the fit span (burst +
/// aspiration: the burst edge dominates and the split hugged the search limit, 9 ms into the
/// aspiration). Frame-level voicing decides where shifting may start; refinement may only take more
/// out of it.
/// After refinement, aperiodic segments grow this far into shiftable neighbours: one micro-block, the
/// refinement's resolution, so no consonant edge is left inside a shifted segment.
constexpr double kConsonantGuardSec = 0.001;
/// Energy floor for the fit: digital silence and -90 dBFS noise are equally "nothing".
constexpr double kFloorDb = -90.0;
/// Fit feature scales: 10 dB of level ~ 0.1 of HF fraction (a vowel->sibilant change is ~0.7).
constexpr double kFitDbScale = 10.0;
constexpr double kFitHfScale = 0.1;

constexpr double kPi = 3.14159265358979323846;

enum Label : uint8_t
{
    kSil,
    kBreath,
    kUnv,
    kVoi,
    kCreak,
    kAper // aperiodic, not yet split into Breath / Unvoiced / Creak
};

SegmentClass toClass(Label l)
{
    switch (l)
    {
    case kBreath: return SegmentClass::Breath;
    case kUnv: return SegmentClass::Unvoiced;
    case kVoi: return SegmentClass::Voiced;
    case kCreak: return SegmentClass::Creak;
    default: return SegmentClass::Silence;
    }
}

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }
bool aperiodic(SegmentClass c) { return c == SegmentClass::Breath || c == SegmentClass::Unvoiced; }

int64_t floorDiv(int64_t a, int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0); }

double toDb(double meanSquare) { return meanSquare > 1e-20 ? 10.0 * std::log10(meanSquare) : -200.0; }

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

double median(std::vector<double> v)
{
    if (v.empty())
        return 0.0;
    const size_t m = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(m), v.end());
    return v[m];
}

struct Seg
{
    int64_t start, end; // local samples
    SegmentClass cls;
    bool keep = false; // short aperiodic segment that could not be widened: never absorbed
};

class Classifier
{
public:
    Classifier(const SampleFetch& fetch, int64_t n, double sr, const PitchTrack& track, int64_t startSample,
               int64_t rs, int64_t re)
        : fetch_(fetch), n_(n), sr_(sr), track_(track), start_(startSample), rs_(rs), re_(re)
    {
        hop_ = track.hop > 0 ? track.hop : std::max(1, static_cast<int>(std::lround(0.005 * sr)));
        half_ = hop_ / 2;
        // RBJ 2nd-order Butterworth lowpass for the NACF input.
        const double w0 = 2.0 * kPi * std::min(kNacfLowpassHz, 0.4 * sr) / sr;
        const double alpha = std::sin(w0) / (2.0 * 0.70710678118654752);
        const double cw = std::cos(w0);
        const double a0 = 1.0 + alpha;
        lp_ = {(1.0 - cw) / 2.0 / a0, (1.0 - cw) / a0, (1.0 - cw) / 2.0 / a0, -2.0 * cw / a0, (1.0 - alpha) / a0};
    }

    std::vector<Segment> run()
    {
        // Local frame j covers block [j*hop - half, j*hop - half + hop). Classify the range's frames plus
        // every frame centred within kSegmentContextSec of the range (as far as the data and the track
        // reach), then clip the segments to the range: labels never depend on where the range starts.
        const int64_t jR0 = floorDiv(rs_ + half_, hop_), jR1 = floorDiv(re_ - 1 + half_, hop_);
        const auto ctx = static_cast<int64_t>(std::ceil(kSegmentContextSec * sr_));
        int64_t tj0 = jR0, tj1 = jR1; // local frame indices the track covers
        if (!track_.frames.empty())
        {
            tj0 = floorDiv(track_.frames.front().samplePos - start_, hop_);
            tj1 = floorDiv(track_.frames.back().samplePos - start_, hop_);
        }
        jFirst_ = std::max({-floorDiv(-(rs_ - ctx), hop_), std::min(jR0, tj0), int64_t{0}});
        jLast_ = std::min({floorDiv(re_ - 1 + ctx, hop_), std::max(jR1, tj1), floorDiv(n_ - 1 + half_, hop_)});
        jFirst_ = std::min(jFirst_, jR0);
        jLast_ = std::max(jLast_, jR1);
        eLo_ = std::max<int64_t>(0, jFirst_ * hop_ - half_);
        eHi_ = std::min<int64_t>(n_, jLast_ * hop_ - half_ + hop_);
        const int64_t ctxFrames = static_cast<int64_t>(std::ceil(kReadContextSec * sr_ / static_cast<double>(hop_)));
        kLo_ = kMicroPerHop * (jFirst_ - ctxFrames);
        const int64_t kHi = kMicroPerHop * (jLast_ + ctxFrames + 1); // exclusive
        readLo_ = std::max<int64_t>(0, microStart(kLo_));
        readHi_ = std::min<int64_t>(n_, microStart(kHi));
        microE_.assign(static_cast<size_t>(kHi - kLo_), 0.0);
        microH_.assign(microE_.size(), 0.0);
        microN_.assign(microE_.size(), 0);
        accumulateMicroBlocks();

        const auto F = static_cast<size_t>(jLast_ - jFirst_ + 1);
        frameDb_.resize(F);
        conf_.assign(F, 0.5);
        hz_.assign(F, 0.0);
        lab_.assign(F, kSil);
        for (size_t f = 0; f < F; ++f)
            frameDb_[f] = levelDb(frameMicroLo(f), frameMicroLo(f) + kEnergyMicroBefore + kEnergyMicroAfter);

        detectActivity();
        detectVoicing();
        labelAperiodic();
        auto segs = buildSegments();
        mergeShort(segs);
        for (size_t i = 1; i < segs.size(); ++i)
            refineBoundary(segs, i);
        guardConsonants(segs);
        return finish(segs);
    }

private:
    // ---- micro-blocks --------------------------------------------------------------------------------
    int64_t microStart(int64_t k) const { return floorDiv(k * hop_, kMicroPerHop) - half_; }
    /// Index into the micro arrays of the first micro-block of frame f's 10 ms energy window.
    int64_t frameMicroLo(size_t f) const
    {
        return kMicroPerHop * (jFirst_ + static_cast<int64_t>(f)) - kEnergyMicroBefore - kLo_;
    }
    int64_t microCount() const { return static_cast<int64_t>(microE_.size()); }

    void accumulateMicroBlocks()
    {
        // RBJ 2nd-order Butterworth highpass at kHfCutHz (kept below Nyquist at low sample rates).
        const double fc = std::min(kHfCutHz, 0.4 * sr_);
        const double w0 = 2.0 * kPi * fc / sr_;
        const double alpha = std::sin(w0) / (2.0 * 0.70710678118654752);
        const double cw = std::cos(w0);
        const double a0 = 1.0 + alpha;
        const double b0 = (1.0 + cw) / 2.0 / a0, b1 = -(1.0 + cw) / a0, b2 = b0;
        const double a1 = -2.0 * cw / a0, a2 = (1.0 - alpha) / a0;
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;

        constexpr size_t kChunk = size_t{1} << 16;
        std::vector<float> buf(kChunk);
        int64_t k = 0; // micro index (relative to kLo_)
        int64_t nextEdge = microStart(kLo_ + 1);
        for (int64_t pos = readLo_; pos < readHi_;)
        {
            const size_t cnt = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(kChunk), readHi_ - pos));
            fetch_(pos, cnt, buf.data());
            for (size_t i = 0; i < cnt; ++i, ++pos)
            {
                while (pos >= nextEdge)
                {
                    ++k;
                    nextEdge = microStart(kLo_ + k + 1);
                }
                const double x = buf[i];
                const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
                x2 = x1;
                x1 = x;
                y2 = y1;
                y1 = y;
                microE_[static_cast<size_t>(k)] += x * x;
                microH_[static_cast<size_t>(k)] += y * y;
                microN_[static_cast<size_t>(k)] += 1;
            }
        }
    }

    /// Mean-square level in dB over micro-blocks [a, b) (clipped to the analysed span).
    double levelDb(int64_t a, int64_t b) const
    {
        a = std::max<int64_t>(a, 0);
        b = std::min<int64_t>(b, microCount());
        double e = 0.0;
        int64_t cnt = 0;
        for (int64_t k = a; k < b; ++k)
        {
            e += microE_[static_cast<size_t>(k)];
            cnt += microN_[static_cast<size_t>(k)];
        }
        return cnt > 0 ? toDb(e / static_cast<double>(cnt)) : -200.0;
    }

    // ---- 1. activity -----------------------------------------------------------------------------------
    void detectActivity()
    {
        const size_t F = lab_.size();
        active_.assign(F, false);
        bool on = false;
        for (size_t f = 0; f < F; ++f)
        {
            if (frameDb_[f] > kSilenceOnDb)
                on = true;
            else if (frameDb_[f] < kSilenceOffDb)
                on = false;
            active_[f] = on;
        }
        // Bridge short silent gaps between active frames.
        const auto maxGap = static_cast<size_t>(kBridgeGapSec * sr_ / static_cast<double>(hop_));
        size_t f = 0;
        while (f < F)
        {
            if (active_[f])
            {
                ++f;
                continue;
            }
            size_t g = f;
            while (g < F && !active_[g])
                ++g;
            if (f > 0 && g < F && g - f <= maxGap)
                std::fill(active_.begin() + static_cast<std::ptrdiff_t>(f), active_.begin() + static_cast<std::ptrdiff_t>(g),
                          true);
            f = g;
        }
        for (size_t i = 0; i < F; ++i)
        {
            lab_[i] = active_[i] ? kAper : kSil;
            if (!active_[i])
                conf_[i] = clamp01(0.5 + (kSilenceOnDb - frameDb_[i]) / 40.0);
        }
    }

    // ---- 2. voicing ------------------------------------------------------------------------------------
    const PitchFrame* trackFrame(size_t f) const
    {
        if (track_.frames.empty())
            return nullptr;
        const int64_t pos = start_ + (jFirst_ + static_cast<int64_t>(f)) * hop_;
        const int64_t i = (pos - track_.frames.front().samplePos) / hop_;
        return &track_.frames[static_cast<size_t>(std::clamp<int64_t>(i, 0, static_cast<int64_t>(track_.frames.size()) - 1))];
    }

    /// Short-window normalised autocorrelation at period sr/hz around frame f's centre, on the signal
    /// lowpassed at kNacfLowpassHz (frication noise of a voiced fricative is high-band; the glottal
    /// periodicity lives below it). jitterTolerant: aligned chunk by chunk (see kNacfJitterFrac).
    double nacf(size_t f, double hz, bool jitterTolerant, double* minChunk = nullptr, double* bestPeriod = nullptr)
    {
        if (minChunk)
            *minChunk = 0.0;
        if (bestPeriod)
            *bestPeriod = 0.0;
        if (!(hz > 0.0))
            return 0.0;
        const double period = sr_ / hz;
        const auto win = static_cast<int64_t>(std::ceil(std::max(kNacfMinWinSec * sr_, kNacfPeriods * period)));
        const int64_t c = (jFirst_ + static_cast<int64_t>(f)) * hop_;
        const int64_t w0 = std::max(readLo_, c - win / 2);
        const int64_t w1 = std::min(readHi_, c + win / 2);
        const auto lagHi = static_cast<int64_t>(std::ceil(period)) + 1;
        if (w1 - w0 <= lagHi + 1)
            return 0.0;
        const int64_t p0 = std::max(readLo_, w0 - static_cast<int64_t>(std::ceil(kNacfPrerollSec * sr_)));
        scratch_.resize(static_cast<size_t>(w1 - p0));
        fetch_(p0, scratch_.size(), scratch_.data());
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (float& v : scratch_)
        {
            const double x = v;
            const double y = lp_.b0 * x + lp_.b1 * x1 + lp_.b2 * x2 - lp_.a1 * y1 - lp_.a2 * y2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            v = static_cast<float>(y);
        }
        const float* w = scratch_.data() + (w0 - p0);
        const int64_t len = w1 - w0;
        // Correlation sums of x[i] against x[i + lag] for i in [i0, i1) (and i + lag inside the window).
        struct Sums
        {
            double xy = 0, xx = 0, yy = 0;
            double r() const
            {
                const double d = std::sqrt(xx * yy);
                return d > 1e-12 ? xy / d : 0.0;
            }
        };
        auto sums = [&](int64_t lag, int64_t i0, int64_t i1) {
            Sums q;
            for (int64_t i = i0; i < i1 && i + lag < len; ++i)
            {
                const double a = w[i], b = w[i + lag];
                q.xy += a * b;
                q.xx += a * a;
                q.yy += b * b;
            }
            return q;
        };
        // Single-lag (jitterTolerant = false): best of the tracked lag +/-1 sample over the whole window.
        // Jitter-tolerant: the comparisons are split into chunks of about half a period, each aligned at
        // its own best lag within kNacfJitterFrac of the tracked period (at least +/-1 sample), and the
        // chunks' sums are pooled. Lags are searched coarse-to-fine in steps well below a quarter cycle
        // of the lowpass edge, so a chunk's correlation peak cannot be stepped over.
        const double jf = !jitterTolerant ? 0.0 : kNacfJitterFrac;
        const int64_t lo = std::max<int64_t>(1, std::min(lagHi - 2, static_cast<int64_t>(std::floor(period * (1.0 - jf)))));
        const int64_t hi = std::min(len - 2, std::max(lagHi, static_cast<int64_t>(std::ceil(period * (1.0 + jf)))));
        const auto step = std::max<int64_t>(1, static_cast<int64_t>(std::floor(sr_ / (4.0 * kNacfLowpassHz))));
        const int64_t usable = len - lo;
        const int64_t chunks = !jitterTolerant ? 1 : std::max<int64_t>(1, std::lround(kNacfChunksPerPeriod * (static_cast<double>(len) / period - 1.0)));
        Sums pooled;
        double lowest = 1.0, lagSum = 0.0, lagW = 0.0;
        for (int64_t k = 0; k < chunks; ++k)
        {
            const int64_t i0 = usable * k / chunks, i1 = usable * (k + 1) / chunks;
            Sums best = sums(lo, i0, i1);
            int64_t bestLag = lo;
            for (int64_t lag = lo + step; lag <= hi; lag += step)
            {
                const Sums q = sums(lag, i0, i1);
                if (q.r() > best.r())
                {
                    best = q;
                    bestLag = lag;
                }
            }
            const int64_t c0 = bestLag;
            for (int64_t lag = std::max(lo, c0 - step + 1); lag <= std::min(hi, c0 + step - 1); ++lag)
            {
                if (lag == c0)
                    continue;
                const Sums q = sums(lag, i0, i1);
                if (q.r() > best.r())
                {
                    best = q;
                    bestLag = lag;
                }
            }
            pooled.xy += best.xy;
            pooled.xx += best.xx;
            pooled.yy += best.yy;
            lagSum += best.xx * static_cast<double>(bestLag);
            lagW += best.xx;
            lowest = std::min(lowest, best.r());
        }
        if (minChunk)
            *minChunk = std::max(0.0, lowest);
        if (bestPeriod)
            *bestPeriod = lagW > 0.0 ? lagSum / lagW : period;
        return std::max(0.0, pooled.r());
    }

    void detectVoicing()
    {
        const size_t F = lab_.size();
        // Tracked voicing inside active audio, each frame re-checked with a short-window NACF at its own
        // f0: the tracker's 50 ms window bridges plosive bursts shorter than ~30 ms.
        std::vector<double> r(F, 1.0);
        for (size_t f = 0; f < F; ++f)
        {
            const PitchFrame* p = trackFrame(f);
            if (active_[f] && p && p->voiced)
            {
                lab_[f] = kVoi;
                hz_[f] = p->hz;
                r[f] = nacf(f, p->hz, true);
                conf_[f] = std::min(clamp01(p->confidence), clamp01(r[f]));
            }
        }
        // Short gaps in the tracker's voicing between voiced frames (period jitter can push its CMND
        // over threshold for a few frames) are voiced when every chunk of every gap frame is periodic
        // once aligned (the lowest chunk correlation, not the energy-pooled one: loud neighbouring
        // vowel periods in the window cannot carry a quiet burst or "h" in the gap).
        const auto maxGap = static_cast<size_t>(std::lround(kJitterGapSec * sr_ / static_cast<double>(hop_)));
        for (size_t f = 1; f < F;)
        {
            if (lab_[f] != kAper || lab_[f - 1] != kVoi)
            {
                ++f;
                continue;
            }
            size_t g = f;
            while (g < F && lab_[g] == kAper)
                ++g;
            if (g < F && lab_[g] == kVoi && g - f <= maxGap)
            {
                bool periodic = true;
                for (size_t i = f; i < g && periodic; ++i)
                {
                    double lowest = 0.0;
                    r[i] = nacf(i, hz_[f - 1], true, &lowest);
                    periodic = lowest >= kNacfVoiced;
                }
                if (periodic)
                    for (size_t i = f; i < g; ++i)
                    {
                        lab_[i] = kVoi;
                        hz_[i] = hz_[f - 1];
                        conf_[i] = r[i];
                    }
            }
            f = g;
        }
        // Carve aperiodic stretches (jitter-tolerant NACF below kNacfVoiced) out of voiced runs: at a run
        // edge any length (blurred onsets and offsets), inside a run at least kMinHoleSec (a single low
        // frame is not a consonant).
        const auto minHole = static_cast<size_t>(std::max(1L, std::lround(kMinHoleSec * sr_ / static_cast<double>(hop_))));
        // A quiet dip inside a tracked run (kDipDb) is periodic only if every aligned chunk is.
        const auto dipReach = static_cast<int64_t>(std::lround(kDipReachSec * sr_ / static_cast<double>(hop_)));
        for (size_t f = 0; f < F; ++f)
        {
            if (lab_[f] != kVoi || r[f] < kNacfVoiced)
                continue;
            double loud = -200.0;
            for (int64_t q = std::max<int64_t>(0, static_cast<int64_t>(f) - dipReach);
                 q <= std::min<int64_t>(static_cast<int64_t>(F) - 1, static_cast<int64_t>(f) + dipReach); ++q)
                if (lab_[static_cast<size_t>(q)] == kVoi)
                    loud = std::max(loud, frameDb_[static_cast<size_t>(q)]);
            if (frameDb_[f] <= loud - kDipDb)
            {
                double lowest = 0.0;
                nacf(f, hz_[f], true, &lowest);
                if (lowest < kNacfVoiced)
                    r[f] = lowest;
            }
        }
        for (size_t f = 0; f < F;)
        {
            if (lab_[f] != kVoi || r[f] >= kNacfVoiced)
            {
                ++f;
                continue;
            }
            size_t g = f;
            while (g < F && lab_[g] == kVoi && r[g] < kNacfVoiced)
                ++g;
            const bool atEdge = f == 0 || lab_[f - 1] != kVoi || g == F || lab_[g] != kVoi;
            if (atEdge || g - f >= minHole)
                for (size_t i = f; i < g; ++i)
                    lab_[i] = kAper;
            f = g;
        }
        // Extend each voiced run outward into periodic active frames the tracker's blur missed.
        const auto blur = static_cast<size_t>(std::lround(kBlurSec * sr_ / static_cast<double>(hop_)));
        std::vector<std::pair<size_t, size_t>> runs;
        for (size_t f = 0; f < F;)
        {
            if (lab_[f] != kVoi)
            {
                ++f;
                continue;
            }
            size_t g = f;
            while (g < F && lab_[g] == kVoi)
                ++g;
            runs.emplace_back(f, g - 1);
            f = g;
        }
        auto extend = [&](size_t from, int dir) {
            const double hz = hz_[from];
            for (size_t k = 1; k <= blur; ++k)
            {
                const auto fi = static_cast<int64_t>(from) + dir * static_cast<int64_t>(k);
                if (fi < 0 || fi >= static_cast<int64_t>(F))
                    break;
                const auto f = static_cast<size_t>(fi);
                if (!active_[f] || lab_[f] != kAper)
                    break;
                const double rr = nacf(f, hz, false);
                if (rr < kNacfVoiced)
                    break;
                if (frameDb_[f] <= frameDb_[from] - kDipDb) // quiet dip: every chunk must be periodic
                {
                    double lowest = 0.0;
                    nacf(f, hz, true, &lowest);
                    if (lowest < kNacfVoiced)
                        break;
                }
                lab_[f] = kVoi;
                hz_[f] = hz;
                conf_[f] = rr;
            }
        };
        for (auto [a, b] : runs)
        {
            extend(a, -1);
            extend(b, +1);
        }
        fryLab_ = lab_; // the fry stage judges the tracker's voicing, see labelAperiodic
        recoverPeriodic();
        mergeVoicedGaps();
        for (size_t f = 0; f < F; ++f)
            for (auto* l : {&lab_, &fryLab_})
                if ((*l)[f] == kVoi && hz_[f] < kCreakMaxHz)
                    (*l)[f] = kCreak; // tracked sub-60 Hz phonation is fry
    }

    /// Periodic voice the tracker rejected (fast scoops and glides, octave-ambiguous frames, quieter
    /// voiced consonants such as nasals between syllables: on fast rap the tracker leaves 2-4 s per
    /// 30 s of such voice unvoiced, which then stayed at the original pitch between shifted syllables).
    /// From each voiced run edge, step outward through active aperiodic frames while every chunk of
    /// the frame is periodic once aligned (the strict gap-fill test: lowest chunk >= kNacfVoiced) at
    /// the running f0, which follows the measured period frame by frame; the frame's own rejected
    /// tracker candidate (or its octave) is tried too when it lies within kRecoverCandFrac (and the
    /// pooled NACF must reach kRecoverPooled). Rough or dark voice passes instead with a pooled NACF of
    /// kRecoverRoughPooled when it is Breath level or louder, has no high-band noise and the tracker's
    /// confident rejected candidate continues the f0; up to kRecoverBridgeSec of voice-like frames
    /// failing both may be bridged to a passing frame. Frames quieter than Breath or kDipDb below the
    /// run edge (quiet dips) take neither the candidate nor the rough path nor a bridge and must stay
    /// within kRecoverQuietFrac of the run edge's f0 (a mains hum under a breath is periodic but not
    /// the voice; a short "h" under the vowel is narrowband enough to pass the pooled tests). Noise, sibilants, bursts and breaths fail these tests, so they stay unshifted (#1); the
    /// guards are segments_fast_delivery_guards, segments_guards_low_voice and the "h" regression gate.
    void recoverPeriodic()
    {
        const size_t F = lab_.size();
        std::vector<std::pair<size_t, size_t>> runs;
        for (size_t f = 0; f < F;)
        {
            if (lab_[f] != kVoi)
            {
                ++f;
                continue;
            }
            size_t g = f;
            while (g < F && lab_[g] == kVoi)
                ++g;
            runs.emplace_back(f, g - 1);
            f = g;
        }
        // One frame's test at running f0 `hz`: on success returns true with the frame's measured f0.
        double edgeDb = 0.0; // level of the run edge the current walk started from
        const auto dip = [&](size_t f) { return frameDb_[f] < kBreathMaxDb || frameDb_[f] <= edgeDb - kDipDb; };
        auto passes = [&](size_t f, double hz, double edgeHz, double& newHz, double& conf) {
            // A silent frame (bridged into activity, e.g. a stop closure) is never voice, however
            // periodic the neighbouring vowel inside its NACF window looks.
            if (frameDb_[f] < kSilenceOffDb)
                return false;
            const bool quiet = dip(f); // Breath level, or a quiet dip below the run edge (kDipDb)
            double cands[4] = {hz, 0.0, 0.0, 0.0};
            int nc = 1;
            bool candAgrees = false;
            if (const PitchFrame* p = trackFrame(f); p && p->hz > 0.0f)
                for (double m : {1.0, 0.5, 2.0})
                {
                    const double c = static_cast<double>(p->hz) * m;
                    const double d = std::fabs(c / hz - 1.0);
                    if (!quiet && d <= kRecoverCandFrac && d > kNacfJitterFrac)
                        cands[nc++] = c;
                    candAgrees = candAgrees || (p->confidence >= kRecoverRoughCandConf && d <= kNacfJitterFrac);
                }
            for (int k = 0; k < nc; ++k)
            {
                double lowest = 0.0, period = 0.0;
                const double r = nacf(f, cands[k], true, &lowest, &period);
                const bool strict = lowest >= kNacfVoiced && r >= kRecoverPooled;
                // Rough or dark voice (low f0, codec-limited): no single chunk is clean, but the frame
                // is pooled-periodic, has no high-band noise, is as loud as voice and the tracker's own
                // rejected candidate continues the run's f0.
                const bool rough = !quiet && r >= kRecoverRoughPooled && candAgrees && hfFraction(f) < kMergeMaxHf;
                if (!(strict || rough) || !(period > 0.0))
                    continue;
                if (quiet && std::fabs(sr_ / period / edgeHz - 1.0) > kRecoverQuietFrac)
                    continue;
                if (sr_ / period < kCreakMaxHz) // never drift into the fry range (it would become Creak)
                    continue;
                newHz = sr_ / period;
                conf = r;
                return true;
            }
            return false;
        };
        // A frame that fails but is still voice-like (no high-band noise, pooled NACF >= kMergeNacf at
        // the running f0) may be bridged when a passing frame follows within kRecoverBridgeSec.
        const auto bridge = static_cast<int64_t>(std::lround(kRecoverBridgeSec * sr_ / static_cast<double>(hop_)));
        const auto reach = static_cast<int64_t>(std::lround(kRecoverReachSec * sr_ / static_cast<double>(hop_)));
        auto walk = [&](size_t from, int dir) {
            const double edgeHz = hz_[from];
            edgeDb = frameDb_[from];
            double hz = edgeHz;
            const auto usable = [&](int64_t fi) {
                return fi >= 0 && fi < static_cast<int64_t>(F) && active_[static_cast<size_t>(fi)] && lab_[static_cast<size_t>(fi)] == kAper;
            };
            const int64_t limit = static_cast<int64_t>(from) + dir * reach; // last frame the walk may label
            const auto within = [&](int64_t fi) { return dir > 0 ? fi <= limit : fi >= limit; };
            for (int64_t fi = static_cast<int64_t>(from) + dir; usable(fi) && within(fi);)
            {
                double newHz = 0.0, conf = 0.0;
                if (passes(static_cast<size_t>(fi), hz, edgeHz, newHz, conf))
                {
                    lab_[static_cast<size_t>(fi)] = kVoi;
                    hz_[static_cast<size_t>(fi)] = newHz;
                    conf_[static_cast<size_t>(fi)] = conf;
                    hz = newHz;
                    fi += dir;
                    continue;
                }
                int64_t land = -1;
                for (int64_t k = 1; k <= bridge && land < 0; ++k)
                {
                    const int64_t gi = fi + dir * (k - 1);
                    const auto g = static_cast<size_t>(gi);
                    if (!usable(gi) || dip(g) || hfFraction(g) >= kMergeMaxHf || nacf(g, hz, true) < kMergeNacf)
                        break;
                    if (usable(fi + dir * k) && within(fi + dir * k) && passes(static_cast<size_t>(fi + dir * k), hz, edgeHz, newHz, conf))
                        land = fi + dir * k;
                }
                if (land < 0)
                    break;
                for (int64_t gi = fi; gi != land; gi += dir)
                {
                    lab_[static_cast<size_t>(gi)] = kVoi;
                    hz_[static_cast<size_t>(gi)] = hz;
                    conf_[static_cast<size_t>(gi)] = 0.5;
                }
                lab_[static_cast<size_t>(land)] = kVoi;
                hz_[static_cast<size_t>(land)] = newHz;
                conf_[static_cast<size_t>(land)] = conf;
                hz = newHz;
                fi = land + dir;
            }
        };
        for (auto [a, b] : runs)
        {
            if (hz_[a] >= kCreakMaxHz)
                walk(a, -1);
            if (hz_[b] >= kCreakMaxHz)
                walk(b, +1);
        }
    }

    /// High-band (> kHfCutHz) energy fraction of frame f's 10 ms energy window.
    double hfFraction(size_t f) const
    {
        const int64_t a = std::max<int64_t>(0, frameMicroLo(f));
        const int64_t b = std::min<int64_t>(microCount(), frameMicroLo(f) + kEnergyMicroBefore + kEnergyMicroAfter);
        double e = 0.0, h = 0.0;
        for (int64_t k = a; k < b; ++k)
        {
            e += microE_[static_cast<size_t>(k)];
            h += microH_[static_cast<size_t>(k)];
        }
        return e > 1e-20 ? h / e : 0.0;
    }

    /// Short rigid gaps inside a phrase (see kMergeGapSec): an aperiodic or silent stretch of at most
    /// kMergeGapSec between two voiced runs becomes Voiced when it holds no frication (high-band
    /// fraction), no burst (level jump) and every frame is either periodic at the neighbours' f0
    /// (kMergeNacf) or silent (kSil; a quiet but active frame, e.g. a short "h", must be periodic).
    /// Each such gap was two shifted<->unshifted joins tens of ms apart: an audible pitch flip and a
    /// stutter on fast delivery. Consonants with noise stay unshifted (#1).
    void mergeVoicedGaps()
    {
        const size_t F = lab_.size();
        const auto maxGap = static_cast<size_t>(std::lround(kMergeGapSec * sr_ / static_cast<double>(hop_)));
        const auto nbFrames = static_cast<size_t>(std::max(1L, std::lround(kNeighbourSec * sr_ / static_cast<double>(hop_))));
        for (size_t f = 1; f < F;)
        {
            if (lab_[f - 1] != kVoi || (lab_[f] != kAper && lab_[f] != kSil))
            {
                ++f;
                continue;
            }
            size_t g = f;
            while (g < F && (lab_[g] == kAper || lab_[g] == kSil))
                ++g;
            if (g >= F || lab_[g] != kVoi || g - f > maxGap)
            {
                f = g;
                continue;
            }
            double left = -200.0, right = -200.0;
            for (size_t k = 1; k <= nbFrames && k <= f; ++k)
                left = std::max(left, frameDb_[f - k]);
            for (size_t k = 0; k < nbFrames && g + k < F; ++k)
                right = std::max(right, frameDb_[g + k]);
            const double hzA = hz_[f - 1], hzB = hz_[g];
            bool ok = hzA >= kCreakMaxHz && hzB >= kCreakMaxHz;
            for (size_t i = f; i < g && ok; ++i)
            {
                if (frameDb_[i] > std::max(left, right) + kMergeBurstDb || hfFraction(i) >= kMergeMaxHf)
                {
                    ok = false;
                    break;
                }
                // Silence-like only when the frame is below the activity threshold (a stop closure):
                // quiet but active noise ("h", aspiration) has a low high-band fraction too and must
                // show periodicity like any other frame.
                if (lab_[i] == kSil)
                    continue;
                const double u = (static_cast<double>(i - f) + 1.0) / (static_cast<double>(g - f) + 1.0);
                const double hz = hzA * std::pow(hzB / hzA, u);
                double lowest = 0.0;
                ok = nacf(i, hz, true, &lowest) >= kMergeNacf;
                if (ok && frameDb_[i] <= std::min(left, right) - kDipDb) // quiet dip: every chunk periodic
                    ok = lowest >= kNacfVoiced;
            }
            if (ok)
                for (size_t i = f; i < g; ++i)
                {
                    const double u = (static_cast<double>(i - f) + 1.0) / (static_cast<double>(g - f) + 1.0);
                    lab_[i] = kVoi;
                    hz_[i] = hzA * std::pow(hzB / hzA, u);
                    conf_[i] = 0.5;
                }
            f = g;
        }
    }

    // ---- 3. aperiodic runs -----------------------------------------------------------------------------
    /// High-band fraction of the 2 ms energy starting at micro-block k (micro-blocks k and k + 1).
    double pulseHf(int64_t k) const
    {
        const auto i = static_cast<size_t>(k);
        const double e = microE_[i] + microE_[i + 1];
        return e > 1e-20 ? (microH_[i] + microH_[i + 1]) / e : 0.0;
    }

    /// Whether the local maximum p[i] of a run's 2 ms energies (p[0] starts at micro-block k0) is a
    /// sustained high-band burst rather than a glottal pulse (kPulseMaxHf, kBurstSustain).
    bool burst(const std::vector<double>& p, int64_t i, int64_t k0, int64_t pre) const
    {
        const auto P = static_cast<int64_t>(p.size());
        const double around = std::max(i - pre >= 0 ? p[static_cast<size_t>(i - pre)] : 0.0,
                                       i + pre < P ? p[static_cast<size_t>(i + pre)] : 0.0);
        return pulseHf(k0 + i) >= kPulseMaxHf && around >= kBurstSustain * p[static_cast<size_t>(i)];
    }

    /// Pulse rate (Hz) if frames [a, b] are a pulse train meeting the creak criteria, else 0. Also returns
    /// the fraction of intervals within 25 % of the median (used as confidence).
    double pulseTrainHz(size_t a, size_t b, double& regularity) const
    {
        const int64_t k0 = std::max<int64_t>(0, kMicroPerHop * (jFirst_ + static_cast<int64_t>(a)) - kLo_);
        const int64_t k1 = std::min<int64_t>(microCount() - 1, kMicroPerHop * (jFirst_ + static_cast<int64_t>(b) + 1) - kLo_);
        if (k1 - k0 < 4)
            return 0.0;
        std::vector<double> p(static_cast<size_t>(k1 - k0));
        for (int64_t k = k0; k < k1; ++k)
            p[static_cast<size_t>(k - k0)] = microE_[static_cast<size_t>(k)] + microE_[static_cast<size_t>(k + 1)];
        const double med = median(p);
        const double mx = *std::max_element(p.begin(), p.end());
        if (!(mx > 0.0))
            return 0.0;
        const double microSec = static_cast<double>(hop_) / kMicroPerHop / sr_;
        const auto nms = static_cast<int64_t>(std::max(1.0, std::round(kPulseNmsSec / microSec)));
        const auto pre = static_cast<int64_t>(std::max(1.0, std::round(kOnsetSec / microSec)));
        std::vector<double> peaks; // seconds
        const auto P = static_cast<int64_t>(p.size());
        for (int64_t i = 0; i < P; ++i)
        {
            const double v = p[static_cast<size_t>(i)];
            if (v <= kPulsePeakRatio * med || v < kPulseRelMax * mx)
                continue;
            bool isMax = true;
            for (int64_t d = -nms; d <= nms && isMax; ++d)
            {
                const int64_t q = i + d;
                if (d == 0 || q < 0 || q >= P)
                    continue;
                const double w = p[static_cast<size_t>(q)];
                isMax = d < 0 ? v > w : v >= w; // ties go to the earliest block
            }
            if (isMax && !burst(p, i, k0, pre))
                peaks.push_back(static_cast<double>(i) * microSec);
        }
        if (static_cast<int>(peaks.size()) < kMinCreakPulses)
            return 0.0;
        std::vector<double> iv;
        for (size_t i = 1; i < peaks.size(); ++i)
            iv.push_back(peaks[i] - peaks[i - 1]);
        const double mi = median(iv);
        const double rate = 1.0 / mi;
        const double dur = static_cast<double>(p.size()) * microSec;
        if (rate >= kCreakMaxHz || rate < kCreakMinHz || static_cast<double>(peaks.size()) < kPulseCoverage * dur * rate)
            return 0.0;
        int regular = 0;
        for (double v : iv)
            regular += std::fabs(v - mi) <= 0.25 * mi ? 1 : 0;
        regularity = static_cast<double>(regular) / static_cast<double>(iv.size());
        return rate;
    }

    /// 2 ms energies (sum of two micro-blocks) over frames [a, b], one per micro-block.
    std::vector<double> twoMsEnergies(size_t a, size_t b) const
    {
        const int64_t k0 = std::max<int64_t>(0, kMicroPerHop * (jFirst_ + static_cast<int64_t>(a)) - kLo_);
        const int64_t k1 = std::min<int64_t>(microCount() - 1, kMicroPerHop * (jFirst_ + static_cast<int64_t>(b) + 1) - kLo_);
        std::vector<double> p;
        for (int64_t k = k0; k < k1; ++k)
            p.push_back(microE_[static_cast<size_t>(k)] + microE_[static_cast<size_t>(k + 1)]);
        return p;
    }

    /// Conservative fry fallback for frames [a, b] (aperiodic run, voiced on both sides) that failed
    /// pulseTrainHz: true when the run's 2 ms energy is a low-rate train of sharp-onset pulses as loud
    /// as its neighbours. Sets `score` to the fraction of intervals within 25 % of the median.
    bool looseFry(size_t a, size_t b, double& score) const
    {
        const auto p = twoMsEnergies(a, b);
        const int64_t k0 = std::max<int64_t>(0, kMicroPerHop * (jFirst_ + static_cast<int64_t>(a)) - kLo_);
        if (p.size() < 4)
            return false;
        const double med = median(p);
        const double microSec = static_cast<double>(hop_) / kMicroPerHop / sr_;
        const auto nms = static_cast<int64_t>(std::max(1.0, std::round(kPulseNmsSec / microSec)));
        const auto pre = static_cast<int64_t>(std::max(1.0, std::round(kOnsetSec / microSec)));
        std::vector<double> peaks, peakE, contrast, onset;
        const auto P = static_cast<int64_t>(p.size());
        for (int64_t i = 0; i < P; ++i)
        {
            const double v = p[static_cast<size_t>(i)];
            if (!(v > kLoosePeakRatio * med))
                continue;
            bool isMax = true;
            for (int64_t d = -nms; d <= nms && isMax; ++d)
            {
                const int64_t q = i + d;
                if (d == 0 || q < 0 || q >= P)
                    continue;
                const double w = p[static_cast<size_t>(q)];
                isMax = d < 0 ? v > w : v >= w; // ties go to the earliest block
            }
            if (!isMax || burst(p, i, k0, pre))
                continue;
            peaks.push_back(static_cast<double>(i) * microSec);
            peakE.push_back(v);
            if (i < pre || i >= P - pre)
                continue; // edge pulse: rhythm only (kLooseMinInterior)
            contrast.push_back(med > 0.0 ? v / med : 1e9);
            onset.push_back(p[static_cast<size_t>(i - pre)] / v);
        }
        if (static_cast<int>(peaks.size()) < kLooseMinPulses || static_cast<int>(onset.size()) < kLooseMinInterior)
            return false;
        std::vector<double> iv;
        for (size_t i = 1; i < peaks.size(); ++i)
            iv.push_back(peaks[i] - peaks[i - 1]);
        const double mi = median(iv);
        const double rate = 1.0 / mi;
        const double dur = static_cast<double>(p.size()) * microSec;
        if (rate >= kLooseMaxHz || rate < kLooseMinHz || static_cast<double>(peaks.size()) < kPulseCoverage * dur * rate)
            return false;
        // Pulses spread through the run (not a cluster of a neighbouring vowel's blurred edge)...
        if (*std::max_element(iv.begin(), iv.end()) > kLooseMaxGap * mi || peaks.back() - peaks.front() < kLooseSpan * dur)
            return false;
        // ...standing well above the run's floor, with sharp onsets (narrowband noise such as an "h" has
        // envelope bumps of ~5x its median that rise as slowly as they fall)...
        if (median(contrast) < kLooseContrast || median(onset) > kLooseOnsetRatio)
            return false;
        // ...and as loud as the neighbouring voice: loudest frame within kNeighbourSec inside each side,
        // the quieter side counts.
        const auto nbFrames = static_cast<size_t>(std::max(1L, std::lround(kNeighbourSec * sr_ / static_cast<double>(hop_))));
        double left = -200.0, right = -200.0;
        for (size_t k = 1; k <= nbFrames && k <= a; ++k)
            left = std::max(left, frameDb_[a - k]);
        for (size_t k = 1; k <= nbFrames && b + k < frameDb_.size(); ++k)
            right = std::max(right, frameDb_[b + k]);
        const double perSample = static_cast<double>(2 * hop_) / kMicroPerHop; // samples in a 2 ms energy
        if (toDb(median(peakE) / perSample) < std::min(left, right) - kLooseNeighbourDb)
            return false;
        int regular = 0;
        for (double v : iv)
            regular += std::fabs(v - mi) <= 0.25 * mi ? 1 : 0;
        score = static_cast<double>(regular) / static_cast<double>(iv.size());
        return true;
    }

    void labelAperiodic()
    {
        const size_t F = lab_.size();
        // The fry tests run on the labels as they stood before recoverPeriodic/mergeVoicedGaps (fryLab_,
        // where those frames are still aperiodic): recovered onsets otherwise change which runs touch
        // voice and how long they are, so a burst or breath next to a recovered frame could pass the
        // pulse tests, and a breath run longer than the label context could pass on the part a
        // sub-range sees (#1, design #16). A frame is relabelled Creak only where lab_ still holds it
        // aperiodic; recovered voice stays Voiced.
        std::vector<Label>& L = fryLab_;
        const auto toCreak = [&](size_t i, double c) {
            if (L[i] == kAper)
                L[i] = kCreak;
            if (lab_[i] == kAper)
            {
                lab_[i] = kCreak;
                conf_[i] = c;
            }
        };
        // Fry candidates: maximal runs of aperiodic + tracked-creak frames touching voiced audio (or
        // containing tracked creak). The pulse test runs over the whole run: the tracker often locks
        // onto parts of a jittered fry, splitting the aperiodic remainder into runs too short to judge.
        for (size_t f = 0; f < F;)
        {
            if (L[f] != kAper && L[f] != kCreak)
            {
                ++f;
                continue;
            }
            size_t g = f;
            bool hasAper = false, hasCreak = false;
            for (; g < F && (L[g] == kAper || L[g] == kCreak); ++g)
                (L[g] == kAper ? hasAper : hasCreak) = true;
            const size_t a = f, b = g - 1;
            const bool nextToVoice = (a > 0 && L[a - 1] == kVoi) || (b + 1 < F && L[b + 1] == kVoi);
            double regularity = 0.0;
            if (hasAper && (nextToVoice || hasCreak) && pulseTrainHz(a, b, regularity) > 0.0)
                for (size_t i = a; i <= b; ++i)
                    toCreak(i, clamp01(regularity));
            f = g;
        }
        // Conservative fallback inside a note: a stretch between two voiced runs that still holds
        // aperiodic frames is Creak (shifted with the note) rather than Unvoiced/Breath when it has
        // low-rate sharp pulses (looseFry); sibilants, breaths and "h" fail that test. The stretch spans
        // short tracked-voiced fragments (the tracker locks onto bits of fry) and short silent gaps
        // between quiet pulses, so the test sees the whole fry, not fragments of it.
        const auto shortVoi = static_cast<size_t>(std::lround(kFryVoicedFragmentSec * sr_ / static_cast<double>(hop_)));
        const auto shortSil = static_cast<size_t>(std::lround(kFrySilentGapSec * sr_ / static_cast<double>(hop_)));
        // Run over both labelings; a frame becomes Creak only where both stretches pass (the
        // pre-recovery stretch keeps a stop closure + burst out of a recovered onset's stretch, the
        // post-recovery one keeps a short "h" from riding on the vowel edges recovery took away).
        std::vector<double> loose[2] = {std::vector<double>(F, -1.0), std::vector<double>(F, -1.0)};
        for (int pass = 0; pass < 2; ++pass)
        {
            const std::vector<Label>& M = pass == 0 ? L : lab_;
            auto runEnd = [&](size_t f) { // end (exclusive) of the run of M[f]
                size_t g = f;
                while (g < F && M[g] == M[f])
                    ++g;
                return g;
            };
            for (size_t f = 0; f < F;)
            {
                if (M[f] != kVoi)
                {
                    ++f;
                    continue;
                }
                // f starts a voiced run; the candidate stretch starts at its end.
                const size_t a = runEnd(f);
                size_t g = a;
                bool hasAper = false, closed = false;
                while (g < F)
                {
                    const size_t e = runEnd(g);
                    const Label l = M[g];
                    if (l == kAper || l == kCreak)
                        hasAper = hasAper || l == kAper;
                    else if (l == kSil && e - g > shortSil)
                        break;
                    else if (l == kVoi && (e - g > shortVoi || e == F))
                    {
                        closed = true; // the next long voiced run
                        break;
                    }
                    g = e;
                }
                if (closed && hasAper && g > a)
                {
                    double score = 0.0;
                    if (looseFry(a, g - 1, score))
                        for (size_t i = a; i < g; ++i)
                            loose[pass][i] = score;
                }
                f = std::max(g, a); // a > f: always progresses
            }
        }
        for (size_t i = 0; i < F; ++i)
            if (loose[0][i] >= 0.0 && loose[1][i] >= 0.0)
                toCreak(i, clamp01(kLooseConfidence * loose[1][i]));
        for (size_t f = 0; f < F;)
        {
            if (lab_[f] != kAper)
            {
                ++f;
                continue;
            }
            size_t g = f;
            while (g < F && lab_[g] == kAper)
                ++g;
            // Not creak: quiet aperiodic energy is Breath, loud is Unvoiced (with hysteresis).
            bool breath = frameDb_[f] < kBreathMaxDb;
            for (size_t i = f; i < g; ++i)
            {
                if (breath && frameDb_[i] > kBreathMaxDb + kBreathHystDb)
                    breath = false;
                else if (!breath && frameDb_[i] < kBreathMaxDb - kBreathHystDb)
                    breath = true;
                lab_[i] = breath ? kBreath : kUnv;
                conf_[i] = clamp01(0.5 + std::fabs(frameDb_[i] - kBreathMaxDb) / 20.0);
            }
            f = g;
        }
    }

    // ---- 4. segments -----------------------------------------------------------------------------------
    std::vector<Seg> buildSegments() const
    {
        std::vector<Seg> segs;
        for (size_t f = 0; f < lab_.size(); ++f)
        {
            const int64_t j = jFirst_ + static_cast<int64_t>(f);
            const int64_t s0 = std::max(eLo_, j * hop_ - half_);
            const int64_t s1 = std::min(eHi_, j * hop_ - half_ + hop_);
            if (s1 <= s0)
                continue;
            const SegmentClass c = toClass(lab_[f]);
            if (!segs.empty() && segs.back().cls == c)
                segs.back().end = s1;
            else
                segs.push_back({s0, s1, c});
        }
        return segs;
    }

    static void coalesce(std::vector<Seg>& segs)
    {
        std::vector<Seg> out;
        for (const auto& s : segs)
        {
            if (!out.empty() && out.back().cls == s.cls)
            {
                out.back().end = s.end;
                out.back().keep = out.back().keep || s.keep;
            }
            else
                out.push_back(s);
        }
        segs.swap(out);
    }

    void mergeShort(std::vector<Seg>& segs) const
    {
        const auto minLen = static_cast<int64_t>(std::llround(kMinSegmentSec * sr_));
        while (segs.size() > 1)
        {
            size_t idx = segs.size();
            for (size_t i = 0; i < segs.size(); ++i)
                if (!segs[i].keep && segs[i].end - segs[i].start < minLen &&
                    (idx == segs.size() || segs[i].end - segs[i].start < segs[idx].end - segs[idx].start))
                    idx = i;
            if (idx == segs.size())
                break;
            Seg& s = segs[idx];
            Seg* L = idx > 0 ? &segs[idx - 1] : nullptr;
            Seg* R = idx + 1 < segs.size() ? &segs[idx + 1] : nullptr;
            const bool lShift = !L || shiftable(L->cls), rShift = !R || shiftable(R->cls);
            if (aperiodic(s.cls) && lShift && rShift)
            {
                // A consonant between shiftable neighbours: widen it (never shift it).
                int64_t need = minLen - (s.end - s.start);
                auto take = [&](Seg* nb, int64_t want) {
                    if (!nb)
                        return int64_t{0};
                    return std::clamp<int64_t>(nb->end - nb->start - minLen, 0, want);
                };
                const int64_t fromL = take(L, R ? need / 2 : need);
                s.start -= fromL;
                if (L)
                    L->end = s.start;
                need -= fromL;
                const int64_t fromR = take(R, need);
                s.end += fromR;
                if (R)
                    R->start = s.end;
                need -= fromR;
                if (need > 0)
                {
                    const int64_t extraL = take(L, need); // right side was short: try the left again
                    s.start -= extraL;
                    if (L)
                        L->end = s.start;
                }
                s.keep = true;
                continue;
            }
            // Absorb into a neighbour; a short aperiodic segment prefers an unshifted neighbour.
            Seg* target = nullptr;
            auto better = [&](Seg* c) {
                if (!c)
                    return;
                if (!target)
                {
                    target = c;
                    return;
                }
                if (aperiodic(s.cls) && shiftable(target->cls) != shiftable(c->cls))
                {
                    if (!shiftable(c->cls))
                        target = c;
                    return;
                }
                if (c->end - c->start > target->end - target->start)
                    target = c;
            };
            better(L);
            better(R);
            if (target == L)
                L->end = s.end;
            else
                R->start = s.start;
            segs.erase(segs.begin() + static_cast<std::ptrdiff_t>(idx));
            coalesce(segs);
        }
    }

    // ---- 5. boundary refinement ------------------------------------------------------------------------
    int64_t microOf(int64_t sample) const // micro index (relative) containing sample
    {
        int64_t k = floorDiv((sample + half_) * kMicroPerHop, hop_) - kLo_;
        while (k + 1 < microCount() && microStart(kLo_ + k + 1) <= sample)
            ++k;
        while (k > 0 && microStart(kLo_ + k) > sample)
            --k;
        return std::clamp<int64_t>(k, 0, microCount() - 1);
    }

    void refineBoundary(std::vector<Seg>& segs, size_t i) const
    {
        Seg& L = segs[i - 1];
        Seg& R = segs[i];
        const auto minLen = static_cast<int64_t>(std::llround(kMinSegmentSec * sr_));
        const auto radius = static_cast<int64_t>(std::llround(kRefineRadiusSec * sr_));
        const auto pad = static_cast<int64_t>(std::llround(kFitPadSec * sr_));
        const int64_t b = R.start;
        const int64_t lo = std::max(b - radius, L.start + std::min(minLen, b - L.start));
        const int64_t hi = std::min(b + radius, R.end - std::min(minLen, R.end - b));
        if (lo >= hi)
            return;
        const int64_t f0 = std::max(L.start, lo - pad), f1 = std::min(R.end, hi + pad);
        const int64_t m0 = microOf(f0), m1 = microOf(f1 - 1) + 1; // micro-blocks of the fit window
        const auto M = static_cast<size_t>(m1 - m0);
        if (M < 3)
            return;
        // Features per micro-block (3-block smoothing): level and HF fraction, scaled.
        std::vector<double> u(M), v(M);
        for (size_t q = 0; q < M; ++q)
        {
            const int64_t k = m0 + static_cast<int64_t>(q);
            double e = 0, h = 0;
            int64_t cnt = 0;
            for (int64_t d = -1; d <= 1; ++d)
            {
                const int64_t kk = k + d;
                if (kk < 0 || kk >= microCount())
                    continue;
                e += microE_[static_cast<size_t>(kk)];
                h += microH_[static_cast<size_t>(kk)];
                cnt += microN_[static_cast<size_t>(kk)];
            }
            const double db = cnt > 0 ? toDb(e / static_cast<double>(cnt)) : kFloorDb;
            u[q] = std::max(db, kFloorDb) / kFitDbScale;
            v[q] = (e > 1e-20 ? h / e : 0.0) / kFitHfScale;
        }
        std::vector<double> su(M + 1, 0), sv(M + 1, 0), s2(M + 1, 0);
        for (size_t q = 0; q < M; ++q)
        {
            su[q + 1] = su[q] + u[q];
            sv[q + 1] = sv[q] + v[q];
            s2[q + 1] = s2[q] + u[q] * u[q] + v[q] * v[q];
        }
        auto sse = [&](size_t a, size_t c) { // [a, c)
            const double nq = static_cast<double>(c - a);
            const double du = su[c] - su[a], dv = sv[c] - sv[a];
            return (s2[c] - s2[a]) - (du * du + dv * dv) / nq;
        };
        double best = -1.0;
        int64_t bestPos = b;
        for (size_t q = 1; q < M; ++q) // split before micro-block m0 + q
        {
            const int64_t pos = microStart(kLo_ + m0 + static_cast<int64_t>(q));
            if (pos < lo || pos > hi)
                continue;
            const double c = sse(0, q) + sse(q, M);
            if (best < 0.0 || c < best)
            {
                best = c;
                bestPos = pos;
            }
        }
        if (aperiodic(L.cls) && shiftable(R.cls))
            bestPos = std::max(bestPos, b);
        else if (shiftable(L.cls) && aperiodic(R.cls))
            bestPos = std::min(bestPos, b);
        L.end = bestPos;
        R.start = bestPos;
    }

    void guardConsonants(std::vector<Seg>& segs) const
    {
        const auto minLen = static_cast<int64_t>(std::llround(kMinSegmentSec * sr_));
        const auto guard = std::max<int64_t>(1, std::llround(kConsonantGuardSec * sr_));
        for (size_t i = 1; i < segs.size(); ++i)
        {
            Seg& L = segs[i - 1];
            Seg& R = segs[i];
            int64_t move = 0; // positive: boundary moves right
            if (aperiodic(L.cls) && shiftable(R.cls))
                move = std::clamp<int64_t>(R.end - R.start - minLen, 0, guard);
            else if (shiftable(L.cls) && aperiodic(R.cls))
                move = -std::clamp<int64_t>(L.end - L.start - minLen, 0, guard);
            L.end += move;
            R.start += move;
        }
    }

    std::vector<Segment> finish(const std::vector<Seg>& segs) const
    {
        std::vector<Segment> out;
        out.reserve(segs.size());
        for (const auto& s : segs)
        {
            // Confidence: mean frame confidence of frames centred in the segment with its class.
            double sum = 0.0;
            int cnt = 0;
            const int64_t fa = std::max<int64_t>(0, floorDiv(s.start + hop_ - 1, hop_) - jFirst_);
            const int64_t fb = std::min<int64_t>(static_cast<int64_t>(lab_.size()), floorDiv(s.end + hop_ - 1, hop_) - jFirst_);
            for (int64_t fi = fa; fi < fb; ++fi)
            {
                const auto f = static_cast<size_t>(fi);
                if (toClass(lab_[f]) == s.cls)
                {
                    sum += conf_[f];
                    ++cnt;
                }
            }
            const float conf = cnt > 0 ? static_cast<float>(sum / cnt) : 0.5f;
            // Clip the context-wide segmentation to the requested range.
            const int64_t a = std::max(s.start, rs_), b = std::min(s.end, re_);
            if (b > a)
                out.push_back({start_ + a, start_ + b, s.cls, conf});
        }
        return out;
    }

    const SampleFetch& fetch_;
    int64_t n_;
    double sr_;
    const PitchTrack& track_;
    int64_t start_, rs_, re_;
    int64_t hop_ = 0, half_ = 0;
    std::vector<Label> fryLab_;
    int64_t jFirst_ = 0, jLast_ = 0, eLo_ = 0, eHi_ = 0, kLo_ = 0, readLo_ = 0, readHi_ = 0;
    std::vector<double> microE_, microH_;
    std::vector<int64_t> microN_;
    std::vector<double> frameDb_, conf_, hz_;
    std::vector<Label> lab_;
    std::vector<bool> active_;
    std::vector<float> scratch_;
    struct Biquad
    {
        double b0, b1, b2, a1, a2;
    } lp_{};
};
} // namespace

std::vector<Segment> classifySegments(const SampleFetch& fetch, size_t n, double sr, const PitchTrack& track,
                                      int64_t startSample, int64_t rangeStart, int64_t rangeEnd)
{
    if (!(sr > 0.0))
        throw std::invalid_argument("classifySegments: invalid sample rate");
    const int64_t hop = track.hop > 0 ? track.hop : std::max(1, static_cast<int>(std::lround(0.005 * sr)));
    if (startSample % hop != 0)
        throw std::invalid_argument("classifySegments: startSample must be a multiple of the hop");
    const auto len = static_cast<int64_t>(n);
    if (rangeEnd < 0 || rangeEnd > len)
        rangeEnd = len;
    rangeStart = std::clamp<int64_t>(rangeStart, 0, len);
    if (rangeStart >= rangeEnd || !fetch)
        return {};
    return Classifier(fetch, len, sr, track, startSample, rangeStart, rangeEnd).run();
}

std::vector<Segment> classifySegments(const float* mono, size_t n, double sr, const PitchTrack& track,
                                      int64_t startSample, int64_t rangeStart, int64_t rangeEnd)
{
    if (mono == nullptr)
        return {};
    const SampleFetch fetch = [mono](int64_t i, size_t count, float* dst) {
        std::memcpy(dst, mono + i, count * sizeof(float));
    };
    return classifySegments(fetch, n, sr, track, startSample, rangeStart, rangeEnd);
}
} // namespace hvda
