#pragma once

#include <hvda/engine/Maps.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Vocal sync: align one vocal take (the follower) to the lead take. Framework-free, offline, allocates;
// never used on the audio thread. Positions are timeline samples; both signals are mono mixes at the
// SAME sample rate. See docs/superpowers/specs/2026-12-09-auto-lead-design.md (section 3).

namespace hvda
{
/// Coarse offset between two takes. `offsetSamples`: lead position = follower position + offsetSamples.
struct OffsetEstimate
{
    bool ok = false;
    std::string reason;         ///< why not (readable)
    double offsetSamples = 0.0; ///< sub-frame accurate (parabolic peak fit)
    double confidence = 0.0;    ///< normalised correlation at the peak, 0..1
    double zscore = 0.0;        ///< peak height over the spread of the correlation inside the search range
};

/// Cross-correlation of log-compressed spectral-flux envelopes (5 ms grid) over +/- maxOffsetSec.
OffsetEstimate estimateOffset(const float* lead, size_t leadN, const float* follower, size_t followerN, double sr,
                              double maxOffsetSec = 3.0);

struct SyncParams
{
    double maxOffsetSec = 3.0;
    int toleranceMs = 40;          ///< fine-alignment window around the drift line (alignDub)
    double minOverlapSec = 1.5;    ///< less overlapping audio than this: not attempted
    double minImprovement = 0.03;  ///< envelope correlation gain below this: already in time, left alone
};

struct SyncResult
{
    bool ok = false;               ///< false: map is empty, `reason` says why
    std::string reason;
    bool alreadyInTime = false;    ///< ok, and no meaningful shift is needed (map is empty = identity)
    double coarseOffsetSamples = 0.0;
    double confidence = 0.0;
    /// Follower sample -> lead timeline sample. Monotone, knots only inside the overlap; empty when
    /// alreadyInTime or not ok.
    TimeMap map;
    double p90ShiftMs = 0.0, maxShiftMs = 0.0; ///< |map(x) - x| over knots
    bool usedFineAlignment = false; ///< false: the drift line alone was kept (the fine pass did not help)
};

/// Estimates the warp that puts `follower` on `lead`'s timeline (see the design doc, section 3).
SyncResult alignToLead(const float* lead, size_t leadN, const float* follower, size_t followerN, double sr,
                       const SyncParams& params = {});

/// Tightness and Feel (design section 3): needed shift d = map(x) - x is split into a slow trend s
/// (Hann moving average over `trendSec`) and the fast part f = d - s; the applied shift is
/// tightness * (s + (1 - feel) * f). tightness, feel in [0, 1]. Knots are resampled every `stepSec`
/// over [firstSample, lastSample] of the input map; the result is monotone non-decreasing.
TimeMap blendWarp(const TimeMap& full, double tightness, double feel, double sr, double trendSec = 1.5,
                  double stepSec = 0.02);

/// Fades the shift of `map` (d = out - src) to zero toward the ends of the section [a, b), so that where the
/// aligned copy of a vocal is crossfaded with the unaligned one the two coincide (no comb-filter or doubling).
/// `taperStart` / `taperEnd` say whether unshifted audio really continues at that edge: an edge that is the
/// start or the end of the audio itself keeps its shift. The taper lasts at least `minTaperSec`, and grows with
/// the shift (four times it) up to `maxTaperSec` so a big shift is brought in with a modest stretch. Monotone.
TimeMap taperEnds(const TimeMap& map, int64_t a, int64_t b, double sr, bool taperStart, bool taperEnd, double minTaperSec = 0.25,
                  double maxTaperSec = 1.0);
} // namespace hvda
