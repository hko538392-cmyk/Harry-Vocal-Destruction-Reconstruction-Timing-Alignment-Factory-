#pragma once

#include <hvda/analysis/CrudeNotes.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/engine/Maps.h>

#include <vector>

namespace hvda
{
/// Tuning of humanizedCorrection.
struct HumanizeParams
{
    double strength = 1.0;           ///< 0..1: fraction of the distance to the nearest semitone
    /// Short-note curve. A note's correction is strength x w(d) x (nearest semitone - centre), d = note
    /// length: w = 0 for d <= noCorrectionSec, 1 for d >= fullCorrectionSec, smoothstep in between
    /// (x^2 (3 - 2x), x = (d - noCorrectionSec) / (fullCorrectionSec - noCorrectionSec)). With the
    /// defaults a 100 ms note gets 50 %, 75 ms 16 %, 125 ms 84 %.
    double fullCorrectionSec = 0.150;
    double noCorrectionSec = 0.050;
    /// Transition search: how far either side of the boundary between two touching notes the original
    /// glide is looked for.
    double maxGlideSideSec = 0.080;
    /// Glide fraction thresholds: the glide region runs from the last frame before the boundary whose
    /// progress towards the next note is <= glideLo to the first frame after it whose progress is >= glideHi.
    double glideLo = 0.10;
    double glideHi = 0.90;
    /// Smallest centre interval (cents) whose transition is followed by its glide; closer notes (and notes
    /// with no clear glide) get a linear ramp of +/- fallbackHalfSec (capped at a quarter of each note).
    double minGlideCents = 40.0;
    double fallbackHalfSec = 0.025;
    /// A glide region shorter than this (a near-instant source jump) gets a linear ramp of this length
    /// centred on it instead, so the shift never changes faster than over 20 ms.
    double minGlideSpanSec = 0.020;
};

/// Correct-mode pitch map that keeps a real vocal's motion (task 6.9).
///
/// - Inside a note the shift is constant, so vibrato, drift, scoops and falls are kept exactly (the
///   whole note moves by one amount).
/// - Short notes are corrected less (HumanizeParams short-note curve): on fast delivery a note under
///   150 ms is mostly a glide whose "centre" is not a sung pitch, and pulling it to the grid sounds tuned.
/// - Between touching notes the shift changes across the ORIGINAL transition: where the source glides
///   from note A's centre cA to note B's centre cB, with progress phi(t) = (c(t) - cA) / (cB - cA)
///   (c = voiced track frames, 3-frame median), the region runs from the last frame tA (within
///   maxGlideSideSec before the boundary) with phi <= glideLo to the first frame tB (within
///   maxGlideSideSec after) with phi >= glideHi, and the shift there is
///   sA + (sB - sA) * clamp((phi - phi(tA)) / (phi(tB) - phi(tA)), 0, 1): continuous with the held
///   shifts at both ends, and the output contour inside is an affine image of the singer's glide (its
///   shape, rescaled to the corrected interval) instead of the source glide plus a 10 ms ramp. Frames
///   outside the region hold sA / sB. Where no glide is found (or |cB - cA| < minGlideCents) a linear
///   ramp of +/- fallbackHalfSec is used; a region shorter than minGlideSpanSec (a near-instant jump)
///   becomes a linear ramp of that length centred on it.
/// - Notes separated by Silence / Breath / Unvoiced need no ramp (the engine never shifts those).
///
/// `notes` as from crudeNotes (ascending, non-overlapping); `track` the same track. Knots are strictly
/// ascending; the result is a pure function of its inputs.
PitchMap humanizedCorrection(const std::vector<CrudeNote>& notes, const PitchTrack& track, double sr,
                             const HumanizeParams& params = {});

/// The short-note weight w(d) used above (exposed for tests and tools).
double humanizeNoteWeight(double noteSec, const HumanizeParams& params = {});
} // namespace hvda
