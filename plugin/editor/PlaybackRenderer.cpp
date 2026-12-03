#include "PlaybackRenderer.h"

#include "DocumentController.h"

namespace hvda::plugin
{
namespace
{
/// juce::ReadWriteLock as the core's ProcessingLock.
class JuceProcessingLock : public ProcessingLock
{
public:
    explicit JuceProcessingLock(juce::ReadWriteLock& l) : lock_(l) {}
    bool tryEnterRead() noexcept override { return lock_.tryEnterRead(); }
    void enterRead() noexcept override { lock_.enterRead(); }
    void exitRead() noexcept override { lock_.exitRead(); }

private:
    juce::ReadWriteLock& lock_;
};

/// The renderer's playback regions (called with the processing lock held for reading).
class AraRegions : public RegionSource
{
public:
    AraRegions(juce::ARAPlaybackRenderer& r, double hostRate) : renderer_(r), hostRate_(hostRate) {}
    void collect(std::vector<BlockRegion>& out) override
    {
        for (auto* region : renderer_.getPlaybackRegions())
        {
            auto* mod = region->getAudioModification<HvdaAudioModification>();
            if (mod == nullptr || !mod->handle)
                continue;
            const auto range = region->getSampleRange(hostRate_, juce::ARAPlaybackRegion::IncludeHeadAndTail::no);
            BlockRegion b;
            b.mod = mod->handle;
            b.timing.hostRate = hostRate_;
            b.timing.playbackStart = range.getStart();
            b.timing.playbackEnd = range.getEnd();
            b.timing.modStartSec = region->getStartInAudioModificationTime();
            b.sourceRate = mod->getAudioSource()->getSampleRate();
            out.push_back(std::move(b));
        }
    }

private:
    juce::ARAPlaybackRenderer& renderer_;
    double hostRate_;
};
} // namespace

void HvdaPlaybackRenderer::prepareToPlay(double sampleRate, int maximumSamplesPerBlock, int numChannels,
                                         juce::AudioProcessor::ProcessingPrecision precision, AlwaysNonRealtime alwaysNonRealtime)
{
    juce::ARAPlaybackRenderer::prepareToPlay(sampleRate, maximumSamplesPerBlock, numChannels, precision, alwaysNonRealtime);
    sampleRate_ = sampleRate;
    maxBlock_ = maximumSamplesPerBlock;
    numChannels_ = numChannels;
    processor_.prepare(maximumSamplesPerBlock, numChannels, 256);
}

void HvdaPlaybackRenderer::releaseResources()
{
    juce::ARAPlaybackRenderer::releaseResources();
}

bool HvdaPlaybackRenderer::processBlock(juce::AudioBuffer<float>& buffer, juce::AudioProcessor::Realtime realtime,
                                        const juce::AudioPlayHead::PositionInfo& positionInfo) noexcept
{
    buffer.clear();
    const int n = buffer.getNumSamples();
    if (!positionInfo.getIsPlaying() || n <= 0 || n > maxBlock_)
        return true;

    // Realtime: try-lock, silence while the host edits. Offline: wait for pending analysis / renders
    // outside the lock, then block on it, so a bounce reflects the last edit (PlaybackBlockProcessor).
    JuceProcessingLock lock(owner_.processingLock());
    AraRegions regions(*this, sampleRate_);
    const int64_t blockStart = positionInfo.getTimeInSamples().orFallback(0);
    const int ch = juce::jmin(buffer.getNumChannels(), numChannels_);
    const auto result = processor_.process(owner_.core(), lock, regions, realtime == juce::AudioProcessor::Realtime::yes,
                                           blockStart, n, buffer.getArrayOfWritePointers(), ch);
    if (result == PlaybackBlockProcessor::Result::WaitFailed) // offline only: logging is fine here
        juce::Logger::writeToLog("HVDA Editor: offline render wait failed or timed out at sample "
                                 + juce::String(static_cast<juce::int64>(blockStart))
                                 + "; the block was rendered from what was ready.");
    return true;
}
} // namespace hvda::plugin
