#include "PlaybackRenderer.h"

#include "DocumentController.h"

namespace hvda::plugin
{
void HvdaPlaybackRenderer::prepareToPlay(double sampleRate, int maximumSamplesPerBlock, int numChannels,
                                         juce::AudioProcessor::ProcessingPrecision precision, AlwaysNonRealtime alwaysNonRealtime)
{
    juce::ARAPlaybackRenderer::prepareToPlay(sampleRate, maximumSamplesPerBlock, numChannels, precision, alwaysNonRealtime);
    sampleRate_ = sampleRate;
    maxBlock_ = maximumSamplesPerBlock;
    numChannels_ = numChannels;
    renderer_.prepare(maximumSamplesPerBlock, numChannels);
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

    // Model edits hold the write side; never block the audio thread on them (silence for that block).
    const juce::ScopedTryReadLock lock(owner_.processingLock());
    if (!lock.isLocked())
        return true;

    const int64_t blockStart = positionInfo.getTimeInSamples().orFallback(0);
    const int ch = juce::jmin(buffer.getNumChannels(), numChannels_);
    ControllerCore& core = owner_.core();
    const bool original = core.auditionOriginal();
    for (auto* region : getPlaybackRegions())
    {
        auto* mod = region->getAudioModification<HvdaAudioModification>();
        if (mod == nullptr || !mod->handle)
            continue;
        const auto range = region->getSampleRange(sampleRate_, juce::ARAPlaybackRegion::IncludeHeadAndTail::no);
        RegionTiming t;
        t.hostRate = sampleRate_;
        t.playbackStart = range.getStart();
        t.playbackEnd = range.getEnd();
        t.modStartSec = region->getStartInAudioModificationTime();
        if (blockStart + n <= t.playbackStart || blockStart >= t.playbackEnd)
            continue;
        if (realtime == juce::AudioProcessor::Realtime::no)
        {
            // Offline bounce: wait for analysis + pending renders of exactly the samples this block reads.
            const double srcRate = mod->getAudioSource()->getSampleRate();
            const auto [s, e] = RegionRenderer::sourceRangeFor(t, srcRate, blockStart, n);
            core.waitForRender(*mod->handle, s, e, std::chrono::seconds(60));
        }
        renderer_.render(*mod->handle, t, blockStart, n, buffer.getArrayOfWritePointers(), ch, true, original);
    }
    return true;
}
} // namespace hvda::plugin
