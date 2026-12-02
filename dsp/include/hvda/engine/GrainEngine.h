#pragma once

#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <cstdint>
#include <vector>

namespace hvda
{
/// Diagnostic-only output of GrainEngine::process (filled when GrainEngineDebugOptions::stats is set).
struct GrainEngineDebugStats
{
    struct Gain
    {
        double t;         ///< output position of the synthesis mark
        double raw;       ///< unclamped sqrt(E_src / E_out)
        double smoothed;  ///< gain actually applied at the mark
        bool clamped;     ///< raw outside [-12, +12] dB
        bool unity;       ///< ratio exactly 1 here
    };
    struct Region
    {
        int64_t a, b, B0, B1;
        bool shift;
        bool noPitch;     ///< < 2 marks: fixed 5 ms grid at ratio 1
        int realMarks;
        int gapMarks;     ///< interpolated virtual marks (missed-mark bridging)
        int edgeMarks;    ///< virtual marks extended past the region edges
        int64_t zoneIn, zoneOut; ///< crossfade zone lengths into the rigid neighbours
    };
    std::vector<Gain> gains;
    std::vector<double> gapMarkPos; ///< source positions of interpolated (gap) virtual marks
    std::vector<Region> regions;
};

/// Diagnostic-only switches. The defaults reproduce production behaviour exactly.
struct GrainEngineDebugOptions
{
    bool disableLevelMatch = false; ///< apply gain 1 instead of the level-match gain
    double windowScale = 0.0;       ///< 0: production grains (2.5 periods); else half-length scale (1 = two-period, 1.5 = three-period grains)
    double levelKernelHalfSec = 0.0; ///< 0: production level-match smoothing half-width; else this (seconds)
    double crossfadeSec = -1.0;      ///< < 0: production join crossfade; else this zone length (seconds, >= 1 sample)
    bool edgeGrainCap = false;       ///< grain source reads limited to the region (floor half an interval)
    GrainEngineDebugStats* stats = nullptr;
};

/// TD-PSOLA render engine: applies a PitchMap and a TimeMap to source audio, using the analysis
/// cache (pitch marks + segments) for grain placement.
///
/// Layout. Segments are grouped into regions. Shiftable regions are maximal runs of Voiced/Creak
/// segments. Creak is shifted with its note: it takes the PitchMap value at the nearest edge of the
/// nearest Voiced segment within 300 ms (an adjacent note wins at distance 0); an isolated Creak run
/// with no Voiced segment that close is rigid. Rigid regions are Silence / Breath / Unvoiced (and
/// unshifted isolated Creak). A shiftable segment whose pitch is 0 throughout and whose TimeMap is a
/// pure integer translation is copied bit for bit only if, at placement time, it would land exactly at
/// that translation offset; otherwise it stays shiftable and absorbs the TimeMap change, so 0 c and
/// +1 c give the same timeline. A rigid region is copied unchanged (minus crossfade zones, below) and
/// keeps its length (never pitch-shifted or stretched, design #1): after a shiftable region it lands at
/// outAt(start); inside a run of rigid segments it moves with the run's start (a TimeMap change inside
/// an all-rigid run has nothing to absorb it). A shiftable region fills the output between its rigid
/// neighbours (start = previous rigid end, end = outAt(end); at least 1/4 of its source length),
/// following the TimeMap's shape scaled to fit: stretch is absorbed by voiced audio.
///
/// Shiftable regions. TD-PSOLA on the pitch marks inside the region: a mark interval > 1.6x the median
/// of its (up to four) neighbouring intervals between Voiced marks is a missed mark and is split with
/// interpolated virtual marks (no stretched grain); virtual marks extend the run past each edge (crossfade
/// zone + two periods); a region with fewer than two marks uses a fixed 5 ms grid at ratio 1 (follows the
/// TimeMap, never invents a pitch). Synthesis marks are walked forwards and backwards from the region's
/// first real mark (so onsets keep their timing) over the whole region, never from the requested range:
/// step = P / 2^(cents(u)/1200), u = source time of the mark, P = the selected analysis mark's interval
/// to the next mark (at ratio 1 this reproduces the analysis marks exactly). Each synthesis mark takes the
/// nearest analysis mark's grain: 2.5 periods (asymmetric Hann, half-lengths = 1.25 x the intervals to
/// the neighbouring marks, so each output point blends up to three grains and a repeated or dropped
/// period is never copied whole), read at the exact fractional offset (16-tap Kaiser-sinc) from the source minus
/// its local mean (zero-phase < 35 Hz component: DC / rumble; this is the "per-grain mean removal"),
/// overlap-added and divided by the window sum (floored at 0.5, so octave-down gaps taper instead of
/// being amplified). Window-sum normalisation averages grains of different waveform phase, so its level
/// drifts with the ratio; a level-match gain on the voice band restores it: per synthesis mark,
/// sqrt(source mean square over 2 analysis periods / output mean square over 2 synthesis periods),
/// clamped to +/-12 dB, Hann-smoothed over +/-12.5 ms of the global mark sequence, linear between marks,
/// and exactly 1 where the ratio is exactly 1 across the kernel. The local mean is added back unshifted
/// at the mapped source time.
/// Joins between shiftable and rigid regions get a 5 ms crossfade placed inside the rigid region (the
/// PSOLA output continues 5 ms into it): equal-power for the voice band, linear for the coherent local
/// mean. Shifted voice is therefore never blended with an unshifted copy of itself; the rigid region is
/// bit-identical except for those 5 ms zones (shared out if it is shorter than its zones).
///
/// Stereo: the given marks (mid-derived by the caller) and identical grains drive every channel.
/// process() is a pure function of its inputs: any [outStart, outEnd) is bit-identical to the same
/// samples of a whole render. It allocates (render worker, not the audio thread); no I/O, locks, logs.
class GrainEngine
{
public:
    explicit GrainEngine(double sampleRate);

    /// Renders output samples [outStart, outEnd) into `out` (resized to in's channels x
    /// (outEnd - outStart); out.data[c][i] is output sample outStart + i). Output positions outside the
    /// rendered timeline [0, outputLength) are zero.
    void process(const AudioBuffer& in, const PitchMarks& marks, const std::vector<Segment>& segments,
                 const PitchMap& pitch, const TimeMap& time, AudioBuffer& out, int64_t outStart,
                 int64_t outEnd) const;

    /// End of the rendered timeline (output position of the source end) for these inputs.
    int64_t outputLength(const AudioBuffer& in, const std::vector<Segment>& segments, const PitchMap& pitch,
                         const TimeMap& time) const;

    /// Diagnostic tools only (tools/spike/diagnose); never set in production.
    void setDebugOptions(const GrainEngineDebugOptions& o) { debug_ = o; }

private:
    double sr_;
    GrainEngineDebugOptions debug_{};
    int64_t lfBin_;               ///< local-mean bin size (~1 ms)
    std::vector<double> lfTaps_;  ///< zero-phase lowpass over local-mean bins
};
} // namespace hvda
