#include "EditorView.h"

#include "DocumentController.h"
#include "EditorRenderer.h"
#include "PlaybackRenderer.h"
#include "PluginProcessor.h"
#include "ui/Theme.h"
#include "ui/Workspace.h"

#include <hvda/model/Edit.h>
#include <hvda/plugin/MixSession.h>

#include <atomic>
#include <cmath>
#include <functional>
#include <set>

namespace hvda::plugin
{
/// WorkspaceBackend over the ARA document: tracks are this instance's audio modifications (one lane per
/// take), data comes from ControllerCore. generation() is wait-free and callable from any thread (analysis
/// workers bump it through the core); everything touching the ARA model runs on the message thread.
class AraEditorBackend : public ui::WorkspaceBackend
{
public:
    AraEditorBackend(HvdaEditorComponent& owner, HvdaDocumentController& dc) : owner_(owner), core_(&dc.core()), mix_(dc.core()) {}

    ~AraEditorBackend() override
    {
        if (auditionSetByUs_)
            setAuditionOriginal(false); // never leave the document on "original" after the editor closes
    }

    uint64_t generation() const noexcept override { return core_->uiGeneration() + structure_.load(); }

    /// Message thread (editor timer): bumps the generation when the set of takes, their names or their
    /// timeline positions changed (ARA model changes do not pass through the core).
    void pollStructure()
    {
        std::size_t sig = 0;
        for (const auto& e : collect())
        {
            const auto h = std::hash<std::string>()(e.mod->registeredId) ^ (std::hash<std::string>()(nameOf(e)) << 1)
                           ^ (std::hash<long long>()(static_cast<long long>(std::llround(e.region->getStartInPlaybackTime() * 1000.0))) << 2)
                           ^ (std::hash<long long>()(static_cast<long long>(std::llround(e.region->getStartInAudioModificationTime() * 1000.0))) << 3);
            sig = sig * 1000003u + h;
        }
        if (sig != signature_)
        {
            signature_ = sig;
            structure_.fetch_add(1);
        }
    }

    std::vector<ui::TrackSnapshot> tracks() override
    {
        std::vector<ui::TrackSnapshot> out;
        for (const auto& e : collect())
        {
            const std::string& id = e.mod->registeredId;
            ui::TrackSnapshot t;
            t.id = id;
            t.name = juce::String::fromUTF8(nameOf(e).c_str());
            const auto* source = e.mod->getAudioSource();
            t.sampleRate = source->getSampleRate();
            t.length = static_cast<int64_t>(source->getSampleCount());
            t.timelineOffset = static_cast<int64_t>(std::llround((e.region->getStartInPlaybackTime() - e.region->getStartInAudioModificationTime()) * t.sampleRate));
            const SourceStatus st = core_->sourceStatus(e.mod->handle->sourceId());
            t.state = st.state;
            t.progress = st.progress;
            t.hashMismatch = st.hashMismatch;
            t.analysis = core_->analysisFor(id);
            const auto edits = core_->editSnapshot(id);
            t.editRevision = edits.revision;
            t.noteEdits = edits.noteEdits;
            t.canUndo = edits.canUndo;
            t.canRedo = edits.canRedo;
            t.outputPending = core_->renderPending(id);
            t.muted = core_->trackMuted(id);
            t.soloed = core_->trackSoloed(id);
            out.push_back(std::move(t));
        }
        std::vector<std::string> ids;
        for (const auto& t : out)
            ids.push_back(t.id);
        mix_.setScope(std::move(ids)); // solo is scoped to this editor's tracks
        return out;
    }

    bool applyNoteEdit(const ui::TrackId& id, const NoteEdit& e) override
    {
        EditOp op;
        op.type = OpType::SetNote;
        op.range = e.anchor;
        op.payload = encodeSetNote(e);
        return core_->applyEdit(id, std::move(op)) != 0;
    }
    bool undo(const ui::TrackId& id) override { return core_->undo(id); }
    bool redo(const ui::TrackId& id) override { return core_->redo(id); }
    void setMuted(const ui::TrackId& id, bool on) override { mix_.setMuted(id, on); }
    void setSoloed(const ui::TrackId& id, bool on) override { mix_.setSoloed(id, on); }

    bool readOutput(const ui::TrackId& id, int64_t start, int n, float* dst) const override
    {
        return core_->readOutputMono(id, start, n, dst); // thread-safe: pins the render state, copies
    }

    bool canAudition() const override { return true; }
    bool auditionOriginal() const override { return core_->auditionOriginal(); }
    void setAuditionOriginal(bool on) override
    {
        // The editor renderer is the audition hook (it adds no audio of its own); when the host gave this
        // instance no editor-renderer role, the same document-wide switch is set directly.
        if (auto* proc = dynamic_cast<HvdaEditorProcessor*>(owner_.getAudioProcessor()))
            if (auto* r = proc->getEditorRenderer<HvdaEditorRenderer>())
            {
                r->setAuditionOriginal(on);
                auditionSetByUs_ = on;
                return;
            }
        core_->setAuditionOriginal(on);
        auditionSetByUs_ = on;
    }

    bool recoveryAvailable() const override { return core_->recoveryAvailable(); }
    bool recoveryHasCopy() const override { return core_->hasRecoveryCandidate(); }
    bool acceptRecovery() override { return core_->acceptRecovery(); }
    void dismissRecovery() override { core_->dismissRecovery(); }

    bool statusIsWarning() override { return core_->offlineRenderFailures() != 0; }

    juce::String statusLine() override
    {
        juce::StringArray parts;
        if (core_->recoveryAvailable())
            parts.add(ui::recoveryNotice(core_->recoveryReasons(), core_->hasRecoveryCandidate()));
        if (const auto failed = core_->offlineRenderFailures(); failed != 0)
            parts.add("Offline bounce: " + juce::String(static_cast<juce::int64>(failed)) + " block(s) rendered before processing finished");
        return parts.joinIntoString("  |  ");
    }

private:
    struct Entry
    {
        HvdaAudioModification* mod;
        juce::ARAPlaybackRegion* region; ///< the first region of the modification on this instance
    };

    static std::string nameOf(const Entry& e)
    {
        if (const char* n = e.region->getName(); n != nullptr && *n != '\0')
            return n;
        if (const char* n = e.mod->getName(); n != nullptr && *n != '\0')
            return n;
        if (const char* n = e.mod->getAudioSource()->getName(); n != nullptr && *n != '\0')
            return n;
        return "Take";
    }

    /// One entry per modification: the regions this instance plays, or (no playback role) the document's.
    std::vector<Entry> collect() const
    {
        std::vector<Entry> out;
        std::set<const HvdaAudioModification*> seen;
        const auto add = [&](juce::ARAPlaybackRegion* region) {
            auto* mod = region->getAudioModification<HvdaAudioModification>();
            if (mod == nullptr || !mod->handle || mod->registeredId.empty() || !seen.insert(mod).second)
                return;
            out.push_back({mod, region});
        };
        auto* proc = dynamic_cast<HvdaEditorProcessor*>(owner_.getAudioProcessor());
        if (proc != nullptr)
            if (auto* pr = proc->getPlaybackRenderer<HvdaPlaybackRenderer>())
            {
                for (auto* region : pr->getPlaybackRegions())
                    add(region);
                return out;
            }
        if (auto* dc = owner_.documentController())
            if (auto* doc = dc->getDocument())
                for (auto* source : doc->getAudioSources())
                    for (auto* mod : source->getAudioModifications<HvdaAudioModification>())
                        for (auto* region : mod->getPlaybackRegions())
                            add(region);
        return out;
    }

    HvdaEditorComponent& owner_;
    ControllerCore* core_;
    MixSession mix_; ///< clears this editor's mute / solo when it closes
    std::atomic<uint64_t> structure_{1};
    std::size_t signature_ = 0;
    bool auditionSetByUs_ = false;
};

HvdaEditorComponent::HvdaEditorComponent(juce::AudioProcessor& p)
    : juce::AudioProcessorEditor(&p), juce::AudioProcessorEditorARAExtension(&p)
{
#if HVDA_DEBUG_HOOKS
    addAndMakeVisible(debugEdit_);
    debugEdit_.onClick = [this] {
        if (auto* dc = documentController())
            dc->debugEditFirstNotes(100.0f);
    };
    addAndMakeVisible(debugCorrupt_);
    debugCorrupt_.onClick = [this] {
        if (auto* dc = documentController())
            dc->core().corruptNextStore();
    };
#endif
    setResizable(true, false); // ARA editors must be resizable
    setResizeLimits(900, 560, 3840, 2400);
    setSize(1100, 700);
    ensureWorkspace();
    startTimerHz(20);
}

HvdaEditorComponent::~HvdaEditorComponent()
{
    stopTimer();
    workspace_.reset(); // joins its derive jobs (they read the backend / core) before the backend goes
    backend_.reset();
}

HvdaDocumentController* HvdaEditorComponent::documentController() const
{
    if (auto* view = getARAEditorView())
        return HvdaDocumentController::from(view->getDocumentController());
    return nullptr;
}

void HvdaEditorComponent::ensureWorkspace()
{
    if (workspace_ || !isARAEditorView())
        return;
    auto* dc = documentController();
    if (dc == nullptr)
        return;
    backend_ = std::make_unique<AraEditorBackend>(*this, *dc);
    workspace_ = std::make_unique<hvda::ui::Workspace>();
    addAndMakeVisible(*workspace_);
    workspace_->setBackend(backend_.get());
    resized();
}

void HvdaEditorComponent::timerCallback()
{
    ensureWorkspace();
    if (backend_)
        backend_->pollStructure();
}

void HvdaEditorComponent::paint(juce::Graphics& g)
{
    g.fillAll(hvda::ui::Theme::bg);
    if (workspace_)
        return;
    auto area = getLocalBounds().reduced(24);
    g.setColour(hvda::ui::Theme::accent);
    g.setFont(hvda::ui::Theme::font(hvda::ui::Theme::FontRole::Title));
    g.drawText("HVDA EDITOR", area.removeFromTop(32), juce::Justification::centredLeft);
    g.setColour(hvda::ui::Theme::textDim);
    g.setFont(hvda::ui::Theme::font(hvda::ui::Theme::FontRole::Body));
    if (!isARAEditorView())
        g.drawFittedText("Use HVDA Editor as an ARA plug-in (e.g. Logic Pro, Reaper). Non-ARA capture arrives in a later version.", area,
                         juce::Justification::topLeft, 3);
    else
        g.drawText("Connecting to the host session...", area.removeFromTop(22), juce::Justification::centredLeft);
}

void HvdaEditorComponent::resized()
{
    auto b = getLocalBounds();
#if HVDA_DEBUG_HOOKS
    auto strip = b.removeFromBottom(28);
    debugEdit_.setBounds(strip.removeFromLeft(240));
    strip.removeFromLeft(8);
    debugCorrupt_.setBounds(strip.removeFromLeft(200));
#endif
    if (workspace_)
        workspace_->setBounds(b);
}
} // namespace hvda::plugin
