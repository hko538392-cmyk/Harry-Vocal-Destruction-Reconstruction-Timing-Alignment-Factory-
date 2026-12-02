#pragma once

#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>
#include <hvda/render/RenderCache.h>

#include <cstdint>
#include <utility>
#include <vector>

namespace hvda
{
/// Context a render unit adds around its voiced run(s), in seconds (design: units snap to
/// Voiced/Creak segment bounds + 50 ms).
inline constexpr double kRenderPadSec = 0.050;

/// Everything a render needs, computed once for the whole file (the "cached global" analysis).
struct RenderInputs
{
    const AudioBuffer* source = nullptr;
    const PitchTrack* track = nullptr;
    const std::vector<Segment>* segments = nullptr;
    const PitchMarks* marks = nullptr; ///< GLOBAL marks (never re-derived per unit)
    PitchMap pitch;                    ///< cents over source samples
    PitchMap formant;                  ///< formant move, cents over source samples
    int formantFftSize = 2048;
};

/// Splits [start, end) at the bounds of the maximal Voiced/Creak runs, so each piece is a whole run
/// or a stretch of non-shiftable audio (a render unit).
std::vector<std::pair<int64_t, int64_t>> splitAtRunBounds(const std::vector<Segment>& segments, int64_t start,
                                                          int64_t end);

/// The sample range [first, last) a render of [start, end) must compute so that its interior equals the
/// whole-file render bit for bit.
///
/// Padding rationale. GrainEngine sub-range renders are bit-exact for the global marks, so only the
/// FormantCorrector constrains the context. Its output sample depends on frames within fftSize / 2 of
/// it, and each frame's parameters (f0, shift, the 5 ms run crossfade, the frame dedupe between
/// adjacent runs) come from the whole Voiced/Creak run it belongs to. The range is therefore (1) closed
/// over runs: every run within fftSize / 2 of the range is included whole, repeatedly; (2) padded by
/// max(50 ms, fftSize / 2) on both sides; (3) snapped down to a multiple of lcm(formant hop, track hop)
/// so the context starts on both global grids (frames then fall on the same positions as in the whole
/// render). Clipped to [0, length).
std::pair<int64_t, int64_t> renderContext(const RenderInputs& in, int64_t start, int64_t end);

/// Default RenderFn body: GrainEngine pitch shift (identity TimeMap) then FormantCorrector over the
/// padded context, keeping only the interior [region.start, region.end). Pure function of its inputs.
/// Requires an identity time base (the formant stage's precondition).
void renderUnit(const RenderInputs& in, const RenderRegion& region, AudioBuffer& out);
} // namespace hvda
