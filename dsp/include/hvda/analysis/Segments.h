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
///    normalised autocorrelation (lowpassed input) at its f0: aperiodic stretches are carved out (the
///    tracker's 50 ms window bridges bursts < ~30 ms and blurs onsets ~25 ms) and run edges extended
///    into periodic frames the tracker missed; voiced frames below 60 Hz are Creak;
/// 3. each remaining aperiodic run touching voiced audio that is a sub-60 Hz pulse train is Creak;
///    otherwise each frame is Breath (quiet) or Unvoiced (loud), with hysteresis;
/// 4. segments shorter than 20 ms are absorbed into a neighbour, except that a short aperiodic
///    segment between shiftable neighbours is widened instead (a consonant is never shifted);
/// 5. every boundary is re-placed at ~1 ms resolution by a two-level least-squares fit of energy and
///    high-frequency fraction around it; Breath/Unvoiced then grow 1 ms into shiftable neighbours.
///
/// Arguments mirror trackPitch: `mono[0]` / fetch(0) is source sample `startSample` (a multiple of the
/// track's hop, else std::invalid_argument); `rangeStart`, `rangeEnd` are local indices (rangeEnd = -1
/// means n). `track` must come from trackPitch over (at least) the same range with the same
/// startSample. Returned segments use source sample positions (startSample + local), are contiguous,
/// non-empty, and cover exactly [startSample + rangeStart, startSample + rangeEnd) (empty result for an
/// empty range). Reads stay inside [rangeStart - (100 ms + hop), rangeEnd + 100 ms + hop) clipped to
/// [0, n), which is inside the tracker's warm-up margin (warmupHops * hop) for its defaults, so lazy
/// analysis of a sub-range only touches samples near that range (design #16).
std::vector<Segment> classifySegments(const SampleFetch& fetch, size_t n, double sr, const PitchTrack& track,
                                      int64_t startSample = 0, int64_t rangeStart = 0, int64_t rangeEnd = -1);

/// Convenience overload over an in-memory buffer.
std::vector<Segment> classifySegments(const float* mono, size_t n, double sr, const PitchTrack& track,
                                      int64_t startSample = 0, int64_t rangeStart = 0, int64_t rangeEnd = -1);
} // namespace hvda
