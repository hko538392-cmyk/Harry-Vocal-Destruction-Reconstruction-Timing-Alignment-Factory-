#pragma once

#include <hvda/io/Wav.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <vector>

/// Deterministic synthetic test signals (mono unless stated). Test support only; not part of hvda_dsp.
namespace hvda::signals
{
AudioBuffer sine(double f, double sec, double sr, double amp = 0.5);
/// Exponential (constant cents/sec) glide f0 -> f1.
AudioBuffer glide(double f0, double f1, double sec, double sr, double amp = 0.5);
/// Sine with sinusoidal pitch modulation of +/- depthCents at rateHz.
AudioBuffer vibrato(double f, double depthCents, double rateHz, double sec, double sr, double amp = 0.5);
/// Uniform white noise in [-amp, amp] from a seeded PRNG; highpassHz > 0 applies a 2nd-order highpass
/// (the filtered output can overshoot amp slightly; it is not renormalised).
AudioBuffer noiseBurst(double sec, double sr, double amp, uint32_t seed, double highpassHz = 0.0);
AudioBuffer silence(double sec, double sr);
/// Glottal pulse train at f0 (jitterPct = per-period random deviation, %) through three 2-pole
/// resonators (bandwidths 80/100/120 Hz); normalised to peak 0.5. `seed` (0 = the default seed) picks
/// the jitter sequence.
AudioBuffer vowel(double f0, std::array<double, 3> formants, double sec, double sr, double jitterPct = 0.0,
                  uint32_t seed = 0u);
/// Pulse positions are fractional (band-limited impulses), so f0 is exact. Impulse train whose successive amplitudes cycle through ampPattern (vocal fry / period doubling).
AudioBuffer pulses(double f0, double sec, double sr, const std::vector<double>& ampPattern, double jitterPct = 0.0);
/// Equal-amplitude sum of harmonics from..to of f0 (no fundamental when from >= 2); peak 0.5.
AudioBuffer harmonics(double f0, int from, int to, double sec, double sr);
AudioBuffer concat(std::initializer_list<AudioBuffer> parts);
/// Adds a DC offset and a sine at rumbleHz, rumbleDb relative to the input's peak.
AudioBuffer withDcAndRumble(const AudioBuffer& buf, double dc, double rumbleHz, double rumbleDb);
/// Synthetic vocal fry: glottal impulses at a mean rate with per-period jitter (uniform, +/- jitterPct
/// of the period, so jitter 40 gives intervals 0.6..1.4 periods) and per-pulse amplitude shimmer
/// (+/- shimmerPct), optionally through the vowel's three formant resonators, optionally with white
/// aspiration noise aspirationDb relative to the pulses' RMS; normalised to the given peak.
struct FryOptions
{
    double meanHz = 45.0;
    double jitterPct = 10.0;
    double shimmerPct = 0.0;
    bool formantFiltered = true;
    double aspirationDb = -200.0;
    double peak = 0.3;
    uint32_t seed = 1u;
};
AudioBuffer fry(double sec, double sr, const FryOptions& opt);
/// Ground truth: the exact (fractional-sample) pulse positions vowel() / pulses() place for the same
/// f0, sec, sr and jitterPct (the impulse is centred there; the vowel's resonators are causal, so this
/// is the glottal epoch).
std::vector<double> vowelPulsePositions(double f0, double sec, double sr, double jitterPct = 0.0, uint32_t seed = 0u);
std::vector<double> pulsesPulsePositions(double f0, double sec, double sr, double jitterPct = 0.0);
/// silence .3, vowel, noise burst, vowel, silence .3 (shared fixture).
AudioBuffer basicSequence(double sr);
} // namespace hvda::signals
