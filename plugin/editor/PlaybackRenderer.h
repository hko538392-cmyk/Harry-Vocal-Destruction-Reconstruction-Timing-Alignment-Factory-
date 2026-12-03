#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <hvda/plugin/PlaybackCore.h>

namespace hvda::plugin
{
class HvdaDocumentController;

/// ARA playback renderer: playback region -> modification -> RenderCache (via the core's handle),
/// handling region offsets and source rate != host rate. Latency 0. processBlock is
/// PlaybackBlockProcessor (framework-free, tested in tests/plugin/offline_bounce_test.cpp): in offline
/// (non-realtime) rendering it waits for the source's analysis and pending renders outside the
/// processing lock, then blocks on the lock and re-checks, so a bounce reflects the last edit; a failed
/// wait is logged and counted (ControllerCore::offlineRenderFailures). Withdrawn sample access is
/// harmless: playback reads only the controller's own copy of the samples, never the host.
class HvdaPlaybackRenderer : public juce::ARAPlaybackRenderer
{
public:
    HvdaPlaybackRenderer(ARA::PlugIn::DocumentController* dc, HvdaDocumentController& owner)
        : juce::ARAPlaybackRenderer(dc), owner_(owner)
    {
    }

    void prepareToPlay(double sampleRate, int maximumSamplesPerBlock, int numChannels,
                       juce::AudioProcessor::ProcessingPrecision precision, AlwaysNonRealtime alwaysNonRealtime) override;
    void releaseResources() override;
    bool processBlock(juce::AudioBuffer<float>& buffer, juce::AudioProcessor::Realtime realtime,
                      const juce::AudioPlayHead::PositionInfo& positionInfo) noexcept override;
    using juce::ARAPlaybackRenderer::processBlock;

private:
    HvdaDocumentController& owner_;
    PlaybackBlockProcessor processor_;
    double sampleRate_ = 48000.0;
    int maxBlock_ = 0;
    int numChannels_ = 2;
};
} // namespace hvda::plugin
