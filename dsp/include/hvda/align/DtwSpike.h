#pragma once

#include <hvda/analysis/Segments.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <cstdint>
#include <utility>
#include <vector>

namespace hvda
{
/// M0b alignment spike (spike quality, not the product API).
struct AlignParams
{
    /// Maximum local warp: the returned map never moves a dub sample more than this from the reference
    /// line (|outAt(x) - x - refOffset(x)| <= toleranceMs). It is also the Sakoe-Chiba band of the DTW
    /// (in 10 ms frames, rounded up). refOffset is the estimated global offset (see alignDub), or, when
    /// hard anchors are given, the line through the anchors' offsets (held constant beyond them).
    int toleranceMs = 25;
    /// (dub source sample, output/guide sample) pairs the map passes through exactly. Not limited by the
    /// tolerance (they define the reference line). An anchor inside a rigid run sets that run's offset.
    std::vector<std::pair<int64_t, int64_t>> hardAnchors;
};

/// Diagnostics of one alignDub call.
struct AlignStats
{
    int64_t dubFrames = 0;      ///< DTW rows (10 ms dub frames)
    int64_t guideFrames = 0;    ///< DTW columns
    int bandFrames = 0;         ///< Sakoe-Chiba radius r (row width 2r + 1)
    int64_t cellsVisited = 0;   ///< DTW cells evaluated (<= dubFrames * (2r + 1))
    int64_t globalOffset = 0;   ///< coarse dub -> guide offset, samples (output = dub + offset)
    int onsetsSnapped = 0;      ///< dub voiced onsets matched to a guide voiced onset
    int onsetsUnsnapped = 0;    ///< dub voiced onsets placed from the DTW path alone
};

/// Time-aligns a dub take to a guide take. Needs nothing but the two buffers (mono or mixed to mono) and
/// their classifySegments() output (no-record rule: Align runs on regions the user picks).
///
/// Returns a TimeMap from DUB SOURCE SAMPLES to OUTPUT SAMPLES, where the output timeline is the guide's
/// timeline (out = guide sample position the dub sample should land on). Both takes must share a sample
/// rate.
///
/// Rigidity (Task 6 ruling): knots sit only at boundaries between shiftable (Voiced/Creak) and rigid
/// (Silence/Breath/Unvoiced) runs of the dub, and inside shiftable runs. Every rigid run is translated
/// with slope exactly 1 (never stretched); all warping happens inside Voiced/Creak, with every knot slope
/// in [0.5, 2] (including runs cut by the buffer edge, whose free end is clamped against the other).
/// The map is therefore strictly monotonic; the one exception is hard anchors that contradict each other
/// (their straight line is used as given).
///
/// Release (phrase-end) error: a rigid gap (silence, breath) carries the offset of the onset after it,
/// so the voiced end before the gap lands off the guide's release by the change of offset across the gap.
/// Each offset lies within the tolerance of the reference line, so this error is at most 2 x toleranceMs
/// (plus the takes' onset-detection difference, a few ms); it is within toleranceMs only when the
/// phrase offsets on either side of the gap differ by at most toleranceMs. The phrase-final vowel absorbs
/// it within the [0.5, 2] slope limits. Only the take's last voiced
/// end is snapped to the guide's.
///
/// Pipeline: (1) global offset: cross-correlation of the two takes' voiced indicators on a 1 ms grid
/// (+/- 500 ms); (2) per-10 ms features (MFCC-13 with per-take mean/variance normalisation, voicing
/// fraction, log-mel spectral-flux onset strength, log-f0 relative to the take's median); (3) DTW
/// (symmetric step pattern, diagonal weight 2, a small penalty per non-diagonal step) inside a
/// Sakoe-Chiba band of radius ceil(toleranceMs / 10 ms) around the reference line; (4) each rigid run's
/// offset is set by snapping the dub voiced onset that follows it to the nearest guide voiced onset
/// within 30 ms of the DTW path's estimate and inside the tolerance (sample-accurate), else from the
/// path (a trailing rigid run snaps the preceding voiced end instead); (5) interior knots every 20 ms
/// inside shiftable runs (none within 40 ms of the run's ends) follow the smoothed path where it departs
/// from the straight line between the run's ends by more than one frame (deviation shrunk by 10 ms),
/// clamped to the tolerance and to slopes in [0.5, 2].
TimeMap alignDub(const AudioBuffer& guide, const AudioBuffer& dub, const std::vector<Segment>& guideSeg,
                 const std::vector<Segment>& dubSeg, const AlignParams& params, AlignStats* stats = nullptr);
} // namespace hvda
