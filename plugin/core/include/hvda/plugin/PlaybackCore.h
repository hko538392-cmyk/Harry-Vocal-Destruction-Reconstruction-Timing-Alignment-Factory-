#pragma once

#include <hvda/plugin/ControllerCore.h>

#include <chrono>
#include <cstdint>
#include <memory>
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
/// The document's processing lock as the playback path sees it (juce::ReadWriteLock in the shell: the
/// host's editing cycle holds the write side, and a pending writer makes tryEnterRead fail).
class ProcessingLock
{
public:
    virtual ~ProcessingLock() = default;
    virtual bool tryEnterRead() noexcept = 0;
    virtual void enterRead() noexcept = 0;
    virtual void exitRead() noexcept = 0;
};

/// One playback region of a block, as collected from the ARA graph.
struct BlockRegion
{
    std::shared_ptr<ModHandle> mod;
    RegionTiming timing;
    double sourceRate = 0.0;
};

/// Lists the renderer's playback regions. Called only with the processing lock held for reading.
class RegionSource
{
public:
    virtual ~RegionSource() = default;
    virtual void collect(std::vector<BlockRegion>& out) = 0;
};

/// The ARA playback renderer's processBlock, framework-free (the JUCE shell only adapts types).
///
/// Realtime: try-locks for reading; while the host edits, the block is silent (never blocks).
/// Offline (bounce): waits for every region's pending analysis / renders WITHOUT holding the lock
/// (edits can land meanwhile), then takes the lock blocking and re-checks under it, waiting again if an
/// edit invalidated something in the meantime, so the bounce reflects the last edit. A failed or
/// timed-out wait still renders what is ready, returns WaitFailed and counts
/// ControllerCore::noteOfflineRenderFailure() (readable by the UI).
class PlaybackBlockProcessor
{
public:
    enum class Result
    {
        Rendered,
        Locked,    ///< realtime block skipped (silent): the host is editing
        WaitFailed ///< offline: a wait failed or timed out; whatever was ready was rendered
    };

    void prepare(int maxBlock, int outChannels, size_t maxRegions = 64);
    /// Clears out[0..outChannels) x n, then renders every region overlapping [blockStart, blockStart + n).
    Result process(ControllerCore& core, ProcessingLock& lock, RegionSource& regions, bool realtime, int64_t blockStart,
                   int n, float* const* out, int outChannels,
                   std::chrono::milliseconds offlineTimeout = std::chrono::seconds(60)) noexcept;

private:
    void renderLocked(bool original, bool applyMix, int64_t blockStart, int n, float* const* out, int outChannels) noexcept;

    RegionRenderer renderer_;
    std::vector<BlockRegion> regions_;
};
} // namespace hvda::plugin
