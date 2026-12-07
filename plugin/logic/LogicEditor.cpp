#include "LogicEditor.h"

#include "LogicProcessor.h"

#include <CaptureBackend.h>
#include <ui/Theme.h>
#include <ui/Workspace.h>

namespace hvda::plugin
{
HvdaLogicEditor::HvdaLogicEditor(HvdaLogicProcessor& p) : juce::AudioProcessorEditor(&p)
{
    backend_ = std::make_unique<hvda::ui::CaptureBackend>(p.engine());
    workspace_ = std::make_unique<hvda::ui::Workspace>();
    addAndMakeVisible(*workspace_);
    workspace_->setBackend(backend_.get());
    setResizable(true, false);
    setResizeLimits(900, 560, 3840, 2400);
    setSize(1100, 700);
}

HvdaLogicEditor::~HvdaLogicEditor()
{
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
} // namespace hvda::plugin
