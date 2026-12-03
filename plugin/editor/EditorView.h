#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

namespace hvda::ui
{
class Workspace;
}

namespace hvda::plugin
{
class HvdaDocumentController;
class AraEditorBackend;

/// ARA editor view role (host selection / hidden region sequences arrive here).
class HvdaEditorView : public juce::ARAEditorView
{
public:
    using juce::ARAEditorView::ARAEditorView;
};

/// The plug-in window. In an ARA host it is the workspace (Stack lanes + Pitch piano roll): every region
/// of the track shows its analysis progress and its notes appear as analysis completes, with no action of
/// the user's (No-record rule: there is no Capture / Transfer control). Outside ARA it says so (the
/// non-ARA capture fallback is M4).
class HvdaEditorComponent : public juce::AudioProcessorEditor,
                            public juce::AudioProcessorEditorARAExtension,
                            private juce::Timer
{
public:
    explicit HvdaEditorComponent(juce::AudioProcessor& p);
    ~HvdaEditorComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    /// The document controller behind this editor's ARA view, or null.
    HvdaDocumentController* documentController() const;

private:
    void timerCallback() override;
    void ensureWorkspace();

    std::unique_ptr<AraEditorBackend> backend_;
    std::unique_ptr<hvda::ui::Workspace> workspace_;
#if HVDA_DEBUG_HOOKS
    juce::TextButton debugEdit_{"Debug: +100 c on first notes"};
    juce::TextButton debugCorrupt_{"Debug: corrupt next store"};
#endif

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HvdaEditorComponent)
};
} // namespace hvda::plugin
