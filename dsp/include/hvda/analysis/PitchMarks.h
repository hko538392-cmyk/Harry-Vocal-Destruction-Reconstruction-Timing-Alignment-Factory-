#pragma once

#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hvda
{
/// Per-period epochs (glottal-closure instants) the TD-PSOLA grain engine centres its grains on.
/// Part of the analysis cache only; never serialized (design #15).
struct PitchMarks
{
    std::vector<int64_t> marks; ///< source-sample positions, strictly ascending
};

/// Places one mark per glottal period inside every Voiced and Creak segment (none in Silence, Breath
/// or Unvoiced: those are never pitch-shifted, design #1).
///
/// Each maximal run of adjacent Voiced/Creak segments is analysed on its own (plus a fixed 25 ms of
/// filter context either side, clipped to the data), so a run's marks depend only on the samples
/// around it, never on block size, call order or the rest of the buffer; the same input gives
/// bit-identical marks. Every stage is odd-symmetric or polarity-free, so an inverted input gives
/// exactly the same marks.
///
/// - Salience: the energy envelope (+/- 0.3 ms) of the LPC residual (pre-emphasised input, 25 ms
///   autocorrelation LPC every 5 ms, crossfaded), low-passed at 3 kHz (zero-phase, twice), which peaks at
///   each glottal excitation whatever its sign. The band above 3 kHz is left out: in recorded voice it
///   carries aspiration/room/codec noise rather than the glottal pulse and fills the gaps between pulses.
/// - Voiced: Viterbi over envelope peaks constrained to the tracker's local period (intervals of
///   0.5-1.6 periods, quadratic deviation cost, a cost per unmarked period), so glides neither skip nor
///   double. When the residual has no clear per-period pulse (median crest factor at the marks below
///   1.6, and below 0.8 of an ideal pulse's for periods too short to reach 1.6, e.g. a pure sinusoid or
///   a residual with no consistent per-period peak),
///   the same Viterbi runs on the peaks of a zero-phase band-passed copy (0.5 x lowest to 1.25 x
///   highest f0), its sign fixed once per run (third moment of the residual): one mark per cycle at a
///   constant phase of the fundamental, never flipping between peak and trough. The mode is chosen
///   once per run from all its Voiced segments' evidence together.
/// - Creak: the creak's own pulses (low-rate, irregular), picked from the envelope strongest-first
///   (at least 25% of the maximum within +/- 20 ms, at least 1/120 s apart), not the tracker's f0.
///   Voiced segments without any voiced tracker frame are treated the same way.
/// - Adjacent segments: a mark closer than half a period to the previous segment's last mark is
///   dropped.
///
/// `mono[0]` is source sample 0 (track and segments use the same positions; analyse whole buffers).
/// `track` gives the local period; frames that are not voiced are bridged from the nearest voiced
/// frame in the same segment.
PitchMarks findPitchMarks(const float* mono, size_t n, double sr, const PitchTrack& track,
                          const std::vector<Segment>& segments);

/// Diagnostic-only: the marking mode chosen for one shiftable run.
struct PitchMarkRunInfo
{
    int64_t lo = 0, hi = 0;
    bool glottal = false;      ///< residual (glottal) marks; false = constant-phase fallback
    bool hasVoiced = false;    ///< run has tracker-guided Voiced segments (mode evidence exists)
    double medianCrest = 0.0, medianClarity = 0.0;
};

/// Same as findPitchMarks (identical marks), also reporting each run's mode (diagnostic tools only).
/// forceGlottal (diagnostic only) keeps residual marks in every run instead of the fallback.
PitchMarks findPitchMarks(const float* mono, size_t n, double sr, const PitchTrack& track,
                          const std::vector<Segment>& segments, std::vector<PitchMarkRunInfo>* runs,
                          bool forceGlottal = false);
} // namespace hvda
