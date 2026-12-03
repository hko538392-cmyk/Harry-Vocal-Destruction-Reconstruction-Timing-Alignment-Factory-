#pragma once

#include <hvda/plugin/ControllerCore.h>

#include <cstdint>
#include <vector>

namespace hvda::plugin
{
/// Where one playback region sits, in the terms the ARA shell gets from juce::ARAPlaybackRegion.
struct RegionTiming
{
    double hostRate = 48000.0;
    int64_t playbackStart = 0; ///< host samples, region start (inclusive), no head/tail
    int64_t playbackEnd = 0;   ///< host samples, region end (exclusive)
    double modStartSec = 0.0;  ///< region start in modification (= source) time, seconds
};

/// Renders playback regions into host blocks. The audio-thread half of the ARA playback renderer.
///
/// - Same rate (source rate == host rate): host sample h plays source sample
///   h - playbackStart + round(modStartSec * rate): integer offsets, so an unedited region is
///   bit-identical to the source at any region offset.
/// - Different rates: host sample h plays the source at the exact (fractional) position
///   modStartSec * srcRate + (h - playbackStart) * srcRate / hostRate, interpolated with a 4-point cubic
///   (Catmull-Rom). Stateless per block, so seeks and loops need no reset. No anti-alias filter when
///   the source rate is above the host rate (M1 limitation).
/// - Channels: equal counts map 1:1; a mono source feeds every output channel; a multichannel source
///   into a mono output is averaged; otherwise extra channels are dropped / zeroed.
/// - Latency 0. No allocation, locks or I/O in render() (scratch is sized in prepare()).
class RegionRenderer
{
public:
    static constexpr int kMaxChannels = 8;
    static constexpr int kMaxRatio = 8; ///< highest source/host rate ratio served (else silence)

    void prepare(int maxBlock, int outChannels);
    /// Renders host samples [blockStart, blockStart + n) of the region into out (adding when `add`,
    /// else writing; samples outside the region are left untouched). Returns false (contributing
    /// nothing) when the modification has no audio yet or the block is not prepared for.
    bool render(const ModHandle& mod, const RegionTiming& t, int64_t blockStart, int n, float* const* out,
                int outChannels, bool add, bool original = false) noexcept;

    /// The source-sample range [first, last) render() reads for the block (for offline waits).
    static std::pair<int64_t, int64_t> sourceRangeFor(const RegionTiming& t, double srcRate, int64_t blockStart, int n);

private:
    void readSource(const ModRender& mr, int64_t pos, int n, int ch, bool original) noexcept;

    int maxBlock_ = 0;
    int capacity_ = 0; ///< scratch frames per channel
    std::vector<std::vector<float>> scratch_;
    std::vector<float*> ptrs_;
};
} // namespace hvda::plugin
