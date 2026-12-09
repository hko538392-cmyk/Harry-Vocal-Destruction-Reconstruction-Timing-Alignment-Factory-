#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

namespace hvda::ui
{
class Workspace;
class CaptureBackend;
}

namespace hvda::plugin
{
class HvdaLogicProcessor;

/// HVDA Editor for Logic's window: the shared Workspace (Stack lanes + Pitch piano roll) over the capture
/// engine. It shows "Play the track once to load it" until the first capture, then per-span progress and
/// the notes as they are analysed. The take carries the host's track name, and the peer discovery probe
/// reports in the workspace's status bar. There is no record / capture / transfer control.
class HvdaLogicEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit HvdaLogicEditor(HvdaLogicProcessor& p);
    ~HvdaLogicEditor() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    void timerCallback() override;

    HvdaLogicProcessor& proc_;
    std::unique_ptr<hvda::ui::CaptureBackend> backend_;
    std::unique_ptr<hvda::ui::Workspace> workspace_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HvdaLogicEditor)
};
} // namespace hvda::plugin
