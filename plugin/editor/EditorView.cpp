#include "EditorView.h"

#include "DocumentController.h"

namespace hvda::plugin
{
namespace
{
const char* stateName(AnalysisState s)
{
    switch (s)
    {
    case AnalysisState::WaitingForAccess:
        return "waiting for audio";
    case AnalysisState::Queued:
        return "queued";
    case AnalysisState::Reading:
        return "reading";
    case AnalysisState::Analysing:
        return "analysing";
    case AnalysisState::Ready:
        return "ready";
    case AnalysisState::Failed:
        return "failed";
    }
    return "";
}
} // namespace

HvdaEditorComponent::HvdaEditorComponent(juce::AudioProcessor& p)
    : juce::AudioProcessorEditor(&p), juce::AudioProcessorEditorARAExtension(&p)
{
#if HVDA_DEBUG_HOOKS
    addAndMakeVisible(debugEdit_);
    debugEdit_.onClick = [this] {
        if (auto* view = getARAEditorView())
            if (auto* dc = HvdaDocumentController::from(view->getDocumentController()))
                dc->debugEditFirstNotes(100.0f);
    };
    addAndMakeVisible(debugCorrupt_);
    debugCorrupt_.onClick = [this] {
        if (auto* view = getARAEditorView())
            if (auto* dc = HvdaDocumentController::from(view->getDocumentController()))
                dc->core().corruptNextStore();
    };
#endif
    setResizable(true, false); // ARA editors must be resizable
    setSize(640, 320);
    startTimerHz(10);
}

HvdaEditorComponent::~HvdaEditorComponent()
{
    stopTimer();
}

void HvdaEditorComponent::timerCallback()
{
    juce::StringArray next;
    if (auto* view = getARAEditorView())
    {
        if (auto* dc = HvdaDocumentController::from(view->getDocumentController()))
        {
            ControllerCore& core = dc->core();
            for (auto* source : dc->getDocument()->getAudioSources())
            {
                const SourceStatus st = core.sourceStatus(source->getPersistentID());
                for (auto* mod : source->getAudioModifications<HvdaAudioModification>())
                    for (auto* region : mod->getPlaybackRegions())
                    {
                        juce::String name = region->getName() != nullptr ? juce::String(region->getName()) : juce::String("Region");
                        juce::String line = name + ": " + stateName(st.state);
                        if (st.state != AnalysisState::Ready && st.state != AnalysisState::Failed)
                            line << " " << juce::roundToInt(st.progress * 100.0f) << "%";
                        else if (st.state == AnalysisState::Ready)
                            line << ", " << static_cast<int>(core.notesFor(mod->registeredId).size()) << " notes";
                        if (st.hashMismatch)
                            line << " (source changed since save: edits kept)";
                        next.add(line);
                    }
            }
            if (core.recoveryAvailable())
                next.add("A newer crash-recovery copy of this session is available.");
            if (const auto failed = core.offlineRenderFailures(); failed != 0)
                next.add("Offline bounce: " + juce::String(static_cast<juce::int64>(failed))
                         + " block(s) rendered before processing finished (wait failed or timed out).");
        }
    }
    if (next != lines_)
    {
        lines_ = next;
        repaint();
    }
}

void HvdaEditorComponent::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xff15171c));
    g.setColour(juce::Colours::white);
    g.setFont(juce::FontOptions(18.0f));
    auto area = getLocalBounds().reduced(16);
    g.drawText("HVDA Editor", area.removeFromTop(28), juce::Justification::centredLeft);
    g.setFont(juce::FontOptions(14.0f));
    if (!isARAEditorView())
    {
        g.drawFittedText("Use HVDA Editor as an ARA plug-in (e.g. Logic Pro, Reaper). Non-ARA capture arrives in a later version.",
                         area, juce::Justification::topLeft, 3);
        return;
    }
    if (lines_.isEmpty())
        g.drawText("No regions on this track yet.", area.removeFromTop(22), juce::Justification::centredLeft);
    for (const auto& l : lines_)
        g.drawText(l, area.removeFromTop(22), juce::Justification::centredLeft);
}

void HvdaEditorComponent::resized()
{
#if HVDA_DEBUG_HOOKS
    auto b = getLocalBounds().reduced(16).removeFromBottom(28);
    debugEdit_.setBounds(b.removeFromLeft(240));
    b.removeFromLeft(8);
    debugCorrupt_.setBounds(b.removeFromLeft(200));
#endif
}
} // namespace hvda::plugin
