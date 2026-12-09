#include "LogicEditor.h"

#include "LogicProcessor.h"

#include <CaptureBackend.h>
#include <ui/Theme.h>
#include <ui/Workspace.h>

namespace hvda::plugin
{
HvdaLogicEditor::HvdaLogicEditor(HvdaLogicProcessor& p) : juce::AudioProcessorEditor(&p), proc_(p)
{
    backend_ = std::make_unique<hvda::ui::CaptureBackend>(p.engine(), p.trackName());
    workspace_ = std::make_unique<hvda::ui::Workspace>();
    addAndMakeVisible(*workspace_);
    workspace_->setBackend(backend_.get());
    workspace_->setPeerStatus(proc_.peerSummary());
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
    if (workspace_)
        workspace_->setBounds(getLocalBounds());
}

void HvdaLogicEditor::timerCallback()
{
    backend_->setTrackName(proc_.trackName());
    workspace_->setPeerStatus(proc_.peerSummary());
}
} // namespace hvda::plugin
