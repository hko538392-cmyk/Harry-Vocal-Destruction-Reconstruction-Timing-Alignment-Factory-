#pragma once

#include <hvda/analysis/CrudeNotes.h>
#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/io/Wav.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace hvda::plugin
{
using ContentHash = std::array<uint8_t, 32>;

/// Content hash of a source: four XXH64 values (seeds 0..3), each over the sample rate, channel count,
/// frame count and the per-channel XXH64 digests of the raw float bits, stored little-endian. Detects
/// a changed or swapped source file; not cryptographic. Pure function of the samples.
ContentHash contentHash(const AudioBuffer& audio);

/// Everything the editor and the renderer need from one audio source, computed once in the
/// background (the "cached global" analysis). Never serialised into the host blob (#15).
struct AnalysedSource
{
    std::shared_ptr<const AudioBuffer> audio;
    ContentHash hash{};
    PitchTrack track;
    std::vector<Segment> segments;
    PitchMarks marks;
    std::vector<CrudeNote> notes;
};

/// Progress in [0, 1]; return false to cancel (analyseSource then returns nullopt).
using AnalysisProgress = std::function<bool(float)>;

/// Pitch track (in hop-aligned chunks, so progress is reported and cancellation is prompt; sub-range
/// tracking equals whole-file tracking by construction), segments, pitch marks and crude notes of the
/// mono mix of `audio`. Progress is mapped into [progressFrom, progressTo].
std::optional<AnalysedSource> analyseSource(std::shared_ptr<const AudioBuffer> audio, const ContentHash& hash,
                                            const AnalysisProgress& progress, float progressFrom = 0.0f,
                                            float progressTo = 1.0f);
} // namespace hvda::plugin
