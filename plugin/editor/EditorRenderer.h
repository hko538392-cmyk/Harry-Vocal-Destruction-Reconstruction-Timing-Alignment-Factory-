#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace hvda::plugin
{
class HvdaDocumentController;

/// ARA editor renderer: the audition hook for A/B. setAuditionOriginal(true) makes every playback
/// renderer of the document play the unprocessed source (edits bypassed) until it is cleared; the
/// editor UI (Task 15) drives it. It adds no audio of its own.
class HvdaEditorRenderer : public juce::ARAEditorRenderer
{
public:
    HvdaEditorRenderer(ARA::PlugIn::DocumentController* dc, HvdaDocumentController& owner)
        : juce::ARAEditorRenderer(dc), owner_(owner)
    {
    }
    ~HvdaEditorRenderer() override;

    void setAuditionOriginal(bool on) noexcept;
    bool auditionOriginal() const noexcept;

    bool processBlock(juce::AudioBuffer<float>&, juce::AudioProcessor::Realtime,
                      const juce::AudioPlayHead::PositionInfo&) noexcept override
    {
        return true;
    }
    using juce::ARAEditorRenderer::processBlock;

private:
    HvdaDocumentController& owner_;
};
} // namespace hvda::plugin
