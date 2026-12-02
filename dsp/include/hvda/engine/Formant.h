#pragma once

#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <complex>
#include <vector>

namespace hvda
{
/// Formant stage run after GrainEngine: cepstral true-envelope correction of the shifted voice.
///
/// TD-PSOLA largely preserves formants; this corrects the residual envelope drift it leaves at large
/// shifts and implements intentional formant moves. Per STFT frame inside a shiftable region, the true
/// envelope (Roebel & Rodet: iterated cepstral smoothing that rises to the spectral peaks) of the
/// original and of the shifted audio is estimated, the original's with cepstral order sr / (2 f0) and
/// the shifted audio's with order sr / (2 ratio f0) (f0 = track.hzAt, ratio = 2^(shift / 1200)), and
/// the shifted spectrum is multiplied by E_orig(f / formantRatio) / E_shifted(f), clamped to
/// +/- 24 dB, with formantRatio = 2^(formantSemis / 1200), then scaled so the frame's energy is
/// unchanged (the envelopes ride on harmonic peaks, whose height grows with sqrt(f0) at equal power,
/// so their raw ratio would change the level; formant correction must not change loudness). Only the
/// magnitude envelope changes; the shifted audio's harmonics and phases are kept.
///
/// Cepstral order: sr / (2 f0) follows the harmonic peaks without resolving them (half the harmonic
/// quefrency sr / f0); e.g. at 48 kHz, 266 at 90 Hz, 120 at 200 Hz, 60 at 400 Hz and 40 at 599 Hz
/// (400 Hz shifted +7 st). f0 below 60 Hz (fry) uses 60 Hz; where the track is unvoiced inside a
/// shiftable run (onsets not yet voiced, mid-vowel dropouts) the nearest voiced track frame inside the
/// same run gives f0; a run with no voiced frame uses a conservatively high 400 Hz (a low order: a
/// wrong guess over-smooths instead of resolving harmonics); the order is capped at fftSize / 4.
///
/// Frames: Hann analysis and synthesis windows of fftSize / 2 samples (21.3 ms at 48 kHz for the
/// default 2048), zero-padded to fftSize (the padding holds the correction filter's impulse response
/// without circular wrap), hop fftSize / 8 (5.3 ms), weighted overlap-add normalised by the window
/// power sum. The correction filter is cepstrally smooth (impulse response about half a period long),
/// so short syllables are not smeared beyond it.
///
/// Rule #1 (design #1): only Voiced and Creak samples are ever changed. Silence, Breath and Unvoiced
/// samples leave apply() bit-identical. Each maximal run of Voiced/Creak segments is crossfaded from
/// the uncorrected to the corrected audio over 5 ms (raised cosine; shared out on runs shorter than
/// 10 ms) placed inside the run, so the joins do not click.
///
/// Units: `shift` and `formantSemis` are PitchMaps, so both are in cents (100 per semitone), over
/// source samples. formantSemis = +200 moves every formant up by 2^(2/12).
///
/// Time base (precondition): `shifted` is a render of `original` WITHOUT time stretching (identity
/// TimeMap), so source and output sample indices coincide and the segments, track and maps index both
/// buffers. Checked cheaply: equal sample rates, channel counts and lengths, else std::invalid_argument.
///
/// Stereo: one correction filter per frame, estimated from the channel mean of each buffer, is applied
/// to every channel (no image shift between channels).
///
/// Identity: when both maps are zero everywhere, apply() returns without touching `shifted`.
///
/// Determinism: apply() is a pure function of its inputs (bit-identical across calls). Frames sit on a
/// fixed grid (multiples of the hop from sample 0) and an output sample depends only on input within
/// fftSize / 2 of it, the segments, the track and the maps there. The interface has no range argument,
/// so "sub-range equals whole" cannot be offered directly; a caller rendering a sub-range must pass
/// buffers that start on the same hop grid and extend fftSize / 2 past the range for bit equality.
///
/// Offline (render worker): allocates per call, never per frame; no I/O, locks or logs.
class FormantCorrector
{
public:
    /// fftSize must be a power of two >= 256, else std::invalid_argument.
    explicit FormantCorrector(double sr, int fftSize = 2048);

    /// `shift` and `formantSemis` values are in CENTS (PitchMap units): formantSemis = +200 is +2 st.
    void apply(const AudioBuffer& original, AudioBuffer& shifted, const PitchTrack& track, const PitchMap& shift,
               const std::vector<Segment>& segments, const PitchMap& formantSemis) const;

private:
    double sr_;
    int n_;     ///< FFT size
    int win_;   ///< analysis / synthesis window length (n_ / 2)
    int hop_;   ///< n_ / 8
    std::vector<double> window_;             ///< Hann, win_ samples
    std::vector<std::complex<double>> twiddles_; ///< e^{-2 pi i k / n_}, k < n_ / 2
    std::vector<int> bitrev_;
};
} // namespace hvda
