#include "LogicEditor.h"

#include "LogicProcessor.h"

#include <CaptureBackend.h>
#include <ui/Theme.h>
#include <ui/Workspace.h>

namespace hvda::plugin
{
HvdaLogicEditor::HvdaLogicEditor(HvdaLogicProcessor& p) : juce::AudioProcessorEditor(&p), proc_(p)
{
    backend_ = std::make_unique<hvda::ui::CaptureBackend>(p.engine());
    workspace_ = std::make_unique<hvda::ui::Workspace>();
    addAndMakeVisible(*workspace_);
    workspace_->setBackend(backend_.get());
    peerStatus_.setFont(juce::Font(juce::FontOptions(12.0f)));
    peerStatus_.setColour(juce::Label::textColourId, hvda::ui::Theme::text);
    peerStatus_.setText(proc_.peerSummary(), juce::dontSendNotification);
    addAndMakeVisible(peerStatus_);
    startTimer(500);
    setResizable(true, false);
    setResizeLimits(900, 560, 3840, 2400);
    setSize(1100, 700);
}

HvdaLogicEditor::~HvdaLogicEditor()
{
    stopTimer();
    workspace_.reset(); // joins its derive jobs (they read the backend / core) before the backend goes
    backend_.reset();
}

void HvdaLogicEditor::paint(juce::Graphics& g)
{
    g.fillAll(hvda::ui::Theme::bg);
}

void HvdaLogicEditor::resized()
{
    auto r = getLocalBounds();
    peerStatus_.setBounds(r.removeFromBottom(20).reduced(6, 0));
    if (workspace_)
        workspace_->setBounds(r);
}

void HvdaLogicEditor::timerCallback()
{
    const auto text = proc_.peerSummary();
    if (peerStatus_.getText() != text)
        peerStatus_.setText(text, juce::dontSendNotification);
}
} // namespace hvda::plugin
