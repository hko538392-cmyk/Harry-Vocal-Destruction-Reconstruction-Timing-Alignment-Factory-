#pragma once

#include <hvda/analysis/PitchTrack.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace hvda
{
/// What a stretch of vocal audio is, as far as pitch editing cares. Only Voiced and Creak are ever
/// pitch-shifted (Creak with its neighbouring note's ratio); Silence, Breath and Unvoiced (consonants)
/// pass through untouched (design #1).
enum class SegmentClass : uint8_t
{
    Silence,
    Breath,   ///< quiet aperiodic energy (inhalations, breathy noise)
    Unvoiced, ///< louder aperiodic energy (fricatives, plosive bursts)
    Voiced,   ///< periodic (includes voiced fricatives: periodic + HF noise)
    Creak     ///< vocal fry: sub-60 Hz pulses next to voiced material
};

/// Half-open [start, end) in source samples.
struct Segment
{
    int64_t start = 0;
    int64_t end = 0;
    SegmentClass cls = SegmentClass::Silence;
    float confidence = 0.0f; ///< [0, 1]
};

/// Label context: every range is classified as if it extended this far beyond each edge (clipped to
/// the data and to the frames `track` covers), and the result is clipped back to the range. A track
/// covering [rangeStart - kSegmentContextSec, rangeEnd + kSegmentContextSec) therefore makes a
/// sub-range result equal to the whole-file result clipped to that range (design #16).
inline constexpr double kSegmentContextSec = 0.150;

/// Pull-style sample access: copy source samples [localIndex, localIndex + count) into dst. The
/// classifier never asks for anything outside [0, n). Lets callers read lazily (e.g. from an ARA host)
/// and lets tests count exactly which samples were read.
using SampleFetch = std::function<void(int64_t localIndex, size_t count, float* dst)>;

/// Labels [rangeStart, rangeEnd) of the source as Silence / Breath / Unvoiced / Voiced / Creak.
///
/// Pipeline (all frames on the tracker's hop grid, all thresholds named constants in Segments.cpp):
/// 1. activity: 10 ms energy against a silence threshold with hysteresis; silent gaps shorter than a
///    fry period are bridged;
/// 2. voicing: the tracker's `voiced` frames inside active audio, each re-checked by a short-window
///    normalised autocorrelation (lowpassed input) at its f0, aligned period by period so period
///    jitter does not read as aperiodicity: gaps of up to 30 ms in the tracker's voicing that are
///    periodic on that measure are filled, aperiodic stretches are carved out (the tracker's 50 ms
///    window bridges bursts < ~30 ms and blurs onsets ~25 ms), and run edges are extended into frames
///    the tracker missed that are periodic at a single lag; then each run keeps growing outward through
///    periodic voice the tracker rejected (scoops, octave-ambiguous frames, rough or dark phonation,
///    voiced consonants), frame by frame for at most 60 ms (well inside kSegmentContextSec) at a running
///    f0 that follows the measured period and stays above 60 Hz, over audible frames, while every
///    aligned chunk is periodic (or, for loud frames without high-band noise whose rejected tracker
///    candidate continues the f0, the pooled measure is), bridging at most 10 ms of voice-like frames;
///    a gap of at most 60 ms left between two voiced runs is merged when it has no high-band noise, no
///    burst, and every frame is periodic at the neighbours' f0 (NACF >= 0.5) or silent (task 6.7: such
///    gaps stayed at the original pitch between shifted syllables); voiced frames below 60 Hz are Creak;
/// 3. (judged on the voicing as it stood before the outward growth and the gap merge, so recovered
///    onsets never change which runs and stretches the fry tests see; the stretch test must pass on
///    both labelings) each remaining aperiodic run touching voiced audio that is a sub-60 Hz pulse
///    train is Creak; a stretch between two voiced runs that fails that test is still Creak when it
///    holds low-rate (20-90 Hz), sharp-onset pulses as loud as its neighbours (conservative: irregular,
///    shimmery or breathy fry is shifted with its note; sibilants, breaths and "h" are noise and fail
///    it); a pulse is never a sustained high-band burst, and in the fallback a pulse within 3 ms of the
///    stretch's ends (often the neighbouring voice's edge pulse) counts for the rhythm only, with at
///    least two pulses inside (task 6.8: a voiceless stop between syllables is never creak); otherwise
///    each frame is Breath (quiet) or Unvoiced (loud), with hysteresis;
/// 4. segments shorter than 20 ms are absorbed into a neighbour, except that a short aperiodic
///    segment between shiftable neighbours is widened instead (a consonant is never shifted);
/// 5. every boundary is re-placed at ~1 ms resolution by a two-level least-squares fit of energy and
///    high-frequency fraction around it (for an aperiodic-to-shiftable boundary the fit starts after a
///    stop's release burst, a high-band run <= 25 ms rising >= 10 dB out of the block before it, so the
///    burst does not pull the boundary back over the aspiration); Breath/Unvoiced then grow 1 ms into
///    shiftable neighbours. Guaranteed (pinned) only for a 30 ms closure, 12 ms burst (peak 0.1-0.3) and
///    -30/-35 dBFS aspiration; with a 20 ms burst or a 20 ms closure the aspiration is usually still
///    voiced (known limitation, see segments_short_inserts_guard_fast; carried to Task 9 corpus checks).
///
/// Arguments mirror trackPitch: `mono[0]` / fetch(0) is source sample `startSample` (a multiple of the
/// track's hop, else std::invalid_argument); `rangeStart`, `rangeEnd` are local indices (rangeEnd = -1
/// means n). `track` must come from trackPitch over (at least) the same range with the same
/// startSample. Returned segments use source sample positions (startSample + local), are contiguous,
/// non-empty, and cover exactly [startSample + rangeStart, startSample + rangeEnd) (empty result for an
/// empty range). The whole pipeline runs over the range plus kSegmentContextSec either side (limited
/// to the data and to the frames `track` covers) and the result is clipped to the range, so with a
/// track covering that context a sub-range result equals the whole-file result clipped to the range
/// (only a decision run longer than the context that crosses a range edge, e.g. > 150 ms of fry or
/// of level hovering inside the silence hysteresis band, can differ). Reads stay inside
/// [rangeStart - (kSegmentContextSec + 40 ms + hop), rangeEnd + kSegmentContextSec + 40 ms + hop)
/// clipped to [0, n), inside the tracker's warm-up margin (warmupHops * hop + hop = 205 ms) for its
/// defaults, so lazy analysis of a sub-range only touches samples near that range (design #16).
std::vector<Segment> classifySegments(const SampleFetch& fetch, size_t n, double sr, const PitchTrack& track,
                                      int64_t startSample = 0, int64_t rangeStart = 0, int64_t rangeEnd = -1);

/// Convenience overload over an in-memory buffer.
std::vector<Segment> classifySegments(const float* mono, size_t n, double sr, const PitchTrack& track,
                                      int64_t startSample = 0, int64_t rangeStart = 0, int64_t rangeEnd = -1);
} // namespace hvda
