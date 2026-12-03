#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace hvda::plugin
{
/// ARA editor view role (host selection / hidden region sequences arrive here). The note editor
/// itself is Task 15.
class HvdaEditorView : public juce::ARAEditorView
{
public:
    using juce::ARAEditorView::ARAEditorView;
};

/// M1 plugin window: per-region analysis progress and note counts, so the user sees analysis happen
/// with no action of their own (No-record rule: there is no Capture / Transfer control in ARA mode).
/// Outside ARA it says so (the non-ARA capture fallback is M4).
class HvdaEditorComponent : public juce::AudioProcessorEditor,
                            public juce::AudioProcessorEditorARAExtension,
                            private juce::Timer
{
public:
    explicit HvdaEditorComponent(juce::AudioProcessor& p);
    ~HvdaEditorComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    void timerCallback() override;
    juce::StringArray lines_;
#if HVDA_DEBUG_HOOKS
    juce::TextButton debugEdit_{"Debug: +100 c on first notes"};
    juce::TextButton debugCorrupt_{"Debug: corrupt next store"};
#endif

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HvdaEditorComponent)
};
} // namespace hvda::plugin
