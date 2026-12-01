#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hvda
{
/// One analysis frame. `samplePos` is the source-sample index of the frame centre and always lies on
/// the global hop grid (a multiple of PitchTrack::hop).
struct PitchFrame
{
    int64_t samplePos = 0;
    /// Estimated f0. For unvoiced frames this is the best rejected candidate (0 when there is none,
    /// e.g. silence); consumers that only want sung pitch should check `voiced` or use hzAt().
    float hz = 0.0f;
    /// Periodicity of the reported candidate in [0, 1] (1 - CMND value; 1 = perfectly periodic).
    float confidence = 0.0f;
    bool voiced = false;
};

struct PitchTrackerConfig
{
    float minHz = 40.f;
    float maxHz = 1400.f;
    int hopSamples = 0; ///< 0 -> round(5 ms * sampleRate)
    /// Base of the voicing decision: a frame is voiced when some CMND dip lies below its lag's
    /// threshold (with Viterbi hysteresis), and such a dip makes every integer multiple of its lag a
    /// suspected sub-octave. The threshold is this value for f0 >= 250 Hz and below 60 Hz (fry is left
    /// to the segment classifier); in between it rises with the period (period jitter is a fraction of
    /// the period, so it lifts the CMND of long periods more), up to 0.75, but only for a dip whose
    /// frame is periodic once each period is aligned on its own (jitter, not noise or hum); a dip at
    /// 2-4x the lag of an equal-or-better dip keeps that dip's threshold.
    float voicingThreshold = 0.15f;
    /// Extra frames decoded (and discarded) either side of the requested range so that sub-range
    /// results equal whole-file results.
    int warmupHops = 40;
};

struct PitchTrack
{
    double sampleRate = 0.0;
    int hop = 0;
    std::vector<PitchFrame> frames; ///< uniformly spaced by `hop`, ascending samplePos

    /// f0 at a source-sample position: interpolated geometrically between the two neighbouring frames
    /// when both are voiced; otherwise the nearer frame's f0 if that frame is voiced; 0 when unvoiced
    /// or the track is empty. Positions outside the track clamp to the first/last frame.
    float hzAt(int64_t samplePos) const;
};

/// pYIN-lite f0 tracker: per frame, the YIN cumulative-mean-normalised difference (CMND) over a
/// 2 * (sr / minHz) sample window (FFT autocorrelation, overlap-normalised so every lag is centred on
/// the frame), parabolic-interpolated CMND dips as candidates (integer-multiple lags of a dip below
/// its lag's voicing threshold are penalised as sub-octaves), then Viterbi over candidates + an unvoiced
/// twin of each candidate (which keeps that candidate's pitch, so a pitch jump across a short unvoiced
/// stretch costs the same as a voiced one) + a plain unvoiced state for frames without candidates, with
/// an octave-jump (cents-proportional) transition penalty. Each frame is band-limited from zero
/// state over a fixed 50 ms pre-roll (4th-order Butterworth highpass at minHz: removes DC / rumble;
/// 4th-order Butterworth lowpass at 4 kHz: makes integer-lag sampling accurate at any sample rate),
/// so a frame's result depends only on the source samples around it, bit for bit.
///
/// Arguments:
/// - `mono`, `n`: the available source samples; `mono[0]` is source sample `startSample`. Outside
///   [0, n) there is no data: analysis windows are clipped to [0, n) (lags limited to half the
///   clipped window), so frames at the very start/end of the data use a shorter window.
/// - `startSample`: source index of mono[0]; must be a multiple of the hop (global hop grid), else
///   std::invalid_argument. Returned samplePos values are source indices (startSample + local).
/// - `rangeStart`, `rangeEnd`: local indices into `mono` (rangeEnd = -1 means n). Frames are produced
///   for every grid position in [rangeStart, rangeEnd). Up to `warmupHops` extra frames either side
///   are decoded from the samples in [rangeStart - warmupHops * hop, rangeEnd + warmupHops * hop)
///   (clipped to [0, n)) and discarded, so a sub-range call returns the same frames as a whole-file
///   call (lazy analysis, design #16). Sample reads stay inside that margin (+ at most one hop: frames
///   are FFT-paired on even global indices, and an edge frame's partner is analysed too) as long as
///   warmupHops * hop >= sr / minHz + 50 ms (true for the defaults); the frames of the range itself
///   always read 2 * sr / minHz + 50 ms of context around their centre.
PitchTrack trackPitch(const float* mono, size_t n, double sr, const PitchTrackerConfig& config = {},
                      int64_t startSample = 0, int64_t rangeStart = 0, int64_t rangeEnd = -1);
} // namespace hvda
