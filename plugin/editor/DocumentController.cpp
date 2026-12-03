#include "DocumentController.h"

#include "EditorRenderer.h"
#include "EditorView.h"
#include "PlaybackRenderer.h"

#include <hvda/persist/SessionMirror.h>

#include <cmath>
#include <cstdlib>

namespace hvda::plugin
{
namespace
{
/// Host sample access for one source, through ARA's host audio reader. Created when the host enables
/// access; the core drops it (destroying the host reader) inside willEnable(false), before access goes.
class AraSourceReader : public SourceReader
{
public:
    explicit AraSourceReader(const juce::ARAAudioSource* source) : reader_(source, false) {}

    bool read(int64_t start, int64_t n, float* const* out, int channels) override
    {
        juce::ignoreUnused(channels);
        return reader_.readAudioSamples(start, n, reinterpret_cast<void* const*>(out));
    }

private:
    ARA::PlugIn::HostAudioReader reader_;
};

SourceDesc descOf(const juce::ARAAudioSource* s)
{
    SourceDesc d;
    d.persistentId = s->getPersistentID();
    d.sampleRate = s->getSampleRate();
    d.channels = static_cast<int>(s->getChannelCount());
    d.length = s->getSampleCount();
    return d;
}

/// ARA notes content for one source (from the background analysis).
class NotesReader : public ARA::PlugIn::ContentReader
{
public:
    NotesReader(const std::vector<CrudeNote>& notes, double sr, const ARA::ARAContentTimeRange* range)
    {
        for (const CrudeNote& n : notes)
        {
            ARA::ARAContentNote c{};
            c.frequency = static_cast<float>(440.0 * std::pow(2.0, static_cast<double>(n.centreCents) / 1200.0));
            c.pitchNumber = static_cast<ARA::ARAPitchNumber>(std::lround(69.0 + static_cast<double>(n.centreCents) / 100.0));
            c.volume = 1.0f;
            c.startPosition = static_cast<double>(n.range.start) / sr;
            c.attackDuration = 0.0;
            c.noteDuration = static_cast<double>(n.range.end - n.range.start) / sr;
            c.signalDuration = c.noteDuration;
            if (range != nullptr
                && (c.startPosition + c.noteDuration <= range->start || c.startPosition >= range->start + range->duration))
                continue;
            notes_.push_back(c);
        }
    }
    ARA::ARAInt32 getEventCount() noexcept override { return static_cast<ARA::ARAInt32>(notes_.size()); }
    const void* getDataForEvent(ARA::ARAInt32 i) noexcept override { return &notes_[static_cast<size_t>(i)]; }

private:
    std::vector<ARA::ARAContentNote> notes_;
};

#if HVDA_DEBUG_CORRUPT_NEXT_STORE
/// Host-testing hook: corrupt the next store when HVDA_DEBUG_CORRUPT_NEXT_STORE=1 is in the host's
/// environment (consumed once) or the marker file ~/Library/Application Support/HVDA/debug/corrupt-next-store
/// exists (deleted when consumed).
bool consumeCorruptRequest()
{
    static std::atomic<bool> envConsumed{false};
    if (const char* e = std::getenv("HVDA_DEBUG_CORRUPT_NEXT_STORE"); e != nullptr && std::string(e) == "1" && !envConsumed.exchange(true))
        return true;
    const auto marker = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                            .getChildFile("Application Support/HVDA/debug/corrupt-next-store");
    if (marker.existsAsFile())
    {
        marker.deleteFile();
        return true;
    }
    return false;
}
#endif
} // namespace

HvdaDocumentController::HvdaDocumentController(const ARA::PlugIn::PlugInEntry* entry,
                                               const ARA::ARADocumentControllerHostInstance* instance)
    : juce::ARADocumentControllerSpecialisation(entry, instance)
{
    ControllerCore::Config cfg;
    cfg.mirrorRoot = defaultSessionsRoot();
    cfg.renderWorkers = juce::jlimit(2, 8, juce::SystemStats::getNumCpus() - 2);
    cfg.analysisWorkers = 2;
    cfg.onSourceStatus = [this](const std::string&) { statusDirty_.store(true); };
    cfg.onModificationChanged = [this](const std::string& id) {
        std::lock_guard<std::mutex> lk(changedMu_);
        changedMods_.insert(id);
    };
    core_ = std::make_unique<ControllerCore>(std::move(cfg));
    startTimerHz(20);
}

HvdaDocumentController::~HvdaDocumentController()
{
    stopTimer();
    core_.reset(); // joins analysis workers, flushes the mirror, frees render state
}

// ---------------------------------------------------------------------------------------------
// model graph

juce::ARAAudioModification* HvdaDocumentController::doCreateAudioModification(juce::ARAAudioSource* audioSource,
                                                                             ARA::ARAAudioModificationHostRef hostRef,
                                                                             const juce::ARAAudioModification* cloneOf) noexcept
{
    // Properties (the persistent ID) arrive after creation: registered in didAddAudioModificationToAudioSource.
    return new HvdaAudioModification(audioSource, hostRef, cloneOf);
}

void HvdaDocumentController::willBeginEditing(juce::ARADocument*)
{
    processingLock_.enterWrite();
}

void HvdaDocumentController::didEndEditing(juce::ARADocument*)
{
    processingLock_.exitWrite();
}

void HvdaDocumentController::registerSource(juce::ARAAudioSource* source)
{
    core_->sourceCreated(descOf(source));
    if (source->isSampleAccessEnabled())
        core_->sampleAccessChanged(source->getPersistentID(), true, std::make_shared<AraSourceReader>(source));
}

void HvdaDocumentController::didAddAudioSourceToDocument(juce::ARADocument*, juce::ARAAudioSource* source)
{
    registerSource(source);
}

void HvdaDocumentController::willDestroyAudioSource(juce::ARAAudioSource* source)
{
    core_->sourceDestroyed(source->getPersistentID());
    analysing_.erase(source);
    notesAnnounced_.erase(source);
}

void HvdaDocumentController::didUpdateAudioSourceProperties(juce::ARAAudioSource* source)
{
    const SourceDesc d = descOf(source);
    const SourceStatus before = core_->sourceStatus(d.persistentId);
    core_->sourceCreated(d); // updates the description
    if (before.audioLoaded)
        core_->sourceContentChanged(d.persistentId); // format may have changed: re-read
}

void HvdaDocumentController::willEnableAudioSourceSamplesAccess(juce::ARAAudioSource* source, bool enable)
{
    if (!enable) // returns once no read is in flight; the host reader is destroyed before access goes
        core_->sampleAccessChanged(source->getPersistentID(), false, nullptr);
}

void HvdaDocumentController::didEnableAudioSourceSamplesAccess(juce::ARAAudioSource* source, bool enable)
{
    if (enable) // No-record rule: this alone starts the background read, hash and analysis
        core_->sampleAccessChanged(source->getPersistentID(), true, std::make_shared<AraSourceReader>(source));
}

void HvdaDocumentController::doUpdateAudioSourceContent(juce::ARAAudioSource* source, juce::ARAContentUpdateScopes scopeFlags)
{
    if (!scopeFlags.affectSamples())
        return; // includes our own notes-content notifications
    core_->sourceContentChanged(source->getPersistentID()); // #30: re-requested as soon as access allows
    if (source->isSampleAccessEnabled())
        core_->sampleAccessChanged(source->getPersistentID(), true, std::make_shared<AraSourceReader>(source));
    notesAnnounced_[source] = false;
}

void HvdaDocumentController::registerModification(HvdaAudioModification* mod)
{
    mod->registeredId = mod->getPersistentID();
    auto* source = mod->getAudioSource();
    mod->handle = core_->modificationCreated(mod->registeredId, source->getPersistentID(), mod->clonedFrom);
}

void HvdaDocumentController::didAddAudioModificationToAudioSource(juce::ARAAudioSource*, juce::ARAAudioModification* mod)
{
    registerModification(static_cast<HvdaAudioModification*>(mod));
}

void HvdaDocumentController::willDestroyAudioModification(juce::ARAAudioModification* mod)
{
    auto* m = static_cast<HvdaAudioModification*>(mod);
    core_->modificationDestroyed(m->registeredId);
    std::lock_guard<std::mutex> lk(changedMu_);
    changedMods_.erase(m->registeredId);
}

// ---------------------------------------------------------------------------------------------
// persistence (never depends on an editor)

bool HvdaDocumentController::doRestoreObjectsFromStream(juce::ARAInputStream& input, const juce::ARARestoreObjectsFilter* filter) noexcept
{
    try
    {
        juce::MemoryBlock block;
        input.readIntoMemoryBlock(block);
        if (input.failed())
            return false;
        RestoreMapping map;
        map.modification = [filter](const std::string& id) -> std::optional<std::string> {
            if (filter == nullptr)
                return id;
            if (auto* m = filter->getAudioModificationToRestoreStateWithID<juce::ARAAudioModification>(id.c_str()))
                return std::string(m->getPersistentID());
            return std::nullopt;
        };
        map.source = [filter](const std::string& id) -> std::optional<std::string> {
            if (filter == nullptr)
                return id;
            if (auto* s = filter->getAudioSourceToRestoreStateWithID<juce::ARAAudioSource>(id.c_str()))
                return std::string(s->getPersistentID());
            return std::nullopt;
        };
        const RestoreReport rep = core_->restore(static_cast<const uint8_t*>(block.getData()), block.getSize(), map);
        if (auto* archiving = getDocumentController()->getHostArchivingController())
            archiving->notifyDocumentUnarchivingProgress(1.0f);
        // Restored edits change the modifications' audio: tell the host (but not as a host-triggered change).
        for (auto* source : getDocument()->getAudioSources())
            for (auto* mod : source->getAudioModifications())
            {
                mod->notifyContentChanged(juce::ARAContentUpdateScopes::samplesAreAffected(), false);
                for (auto* region : mod->getPlaybackRegions())
                    region->notifyContentChanged(juce::ARAContentUpdateScopes::samplesAreAffected(), false);
            }
        return rep.applied;
    }
    catch (...)
    {
        return false;
    }
}

bool HvdaDocumentController::doStoreObjectsToStream(juce::ARAOutputStream& output, const juce::ARAStoreObjectsFilter* filter) noexcept
{
    try
    {
        std::function<bool(const std::string&)> include;
        if (filter != nullptr)
        {
            auto ids = std::make_shared<std::set<std::string>>();
            for (const auto* m : filter->getAudioModificationsToStore<juce::ARAAudioModification>())
                ids->insert(m->getPersistentID());
            include = [ids](const std::string& id) { return ids->count(id) != 0; };
        }
#if HVDA_DEBUG_CORRUPT_NEXT_STORE
        if (consumeCorruptRequest())
            core_->corruptNextStore();
#endif
        const std::vector<uint8_t> bytes = core_->store(include);
        if (auto* archiving = getDocumentController()->getHostArchivingController())
            archiving->notifyDocumentArchivingProgress(1.0f);
        return output.write(bytes.data(), bytes.size());
    }
    catch (...)
    {
        return false;
    }
}

// ---------------------------------------------------------------------------------------------
// content and analysis

bool HvdaDocumentController::doIsAudioSourceContentAvailable(const ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type)
{
    return type == ARA::kARAContentTypeNotes && core_->sourceStatus(audioSource->getPersistentID()).state == AnalysisState::Ready;
}

ARA::ARAContentGrade HvdaDocumentController::doGetAudioSourceContentGrade(const ARA::PlugIn::AudioSource*, ARA::ARAContentType)
{
    return ARA::kARAContentGradeDetected;
}

ARA::PlugIn::ContentReader* HvdaDocumentController::doCreateAudioSourceContentReader(ARA::PlugIn::AudioSource* audioSource,
                                                                                     ARA::ARAContentType type,
                                                                                     const ARA::ARAContentTimeRange* range)
{
    if (type != ARA::kARAContentTypeNotes)
        return nullptr;
    // Notes are per source; any modification of the source reports them.
    const auto& mods = audioSource->getAudioModifications<HvdaAudioModification>();
    if (!mods.empty())
        return new NotesReader(core_->notesFor(mods.front()->registeredId), audioSource->getSampleRate(), range);
    return new NotesReader({}, audioSource->getSampleRate(), range);
}

bool HvdaDocumentController::doIsAudioSourceContentAnalysisIncomplete(const ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type)
{
    return type == ARA::kARAContentTypeNotes && core_->sourceStatus(audioSource->getPersistentID()).state != AnalysisState::Ready;
}

void HvdaDocumentController::doRequestAudioSourceContentAnalysis(ARA::PlugIn::AudioSource* audioSource, std::vector<ARA::ARAContentType> const&)
{
    core_->requestAnalysis(audioSource->getPersistentID()); // already automatic; this only re-queues
}

// ---------------------------------------------------------------------------------------------
// roles

juce::ARAPlaybackRenderer* HvdaDocumentController::doCreatePlaybackRenderer() noexcept
{
    return new HvdaPlaybackRenderer(getDocumentController(), *this);
}

juce::ARAEditorRenderer* HvdaDocumentController::doCreateEditorRenderer() noexcept
{
    return new HvdaEditorRenderer(getDocumentController(), *this);
}

juce::ARAEditorView* HvdaDocumentController::doCreateEditorView() noexcept
{
    return new HvdaEditorView(getDocumentController());
}

// ---------------------------------------------------------------------------------------------
// message-thread timer: crash mirror, host notifications (progress, notes, changed audio)

void HvdaDocumentController::timerCallback()
{
    core_->tick();

    std::set<std::string> changed;
    {
        std::lock_guard<std::mutex> lk(changedMu_);
        changed.swap(changedMods_);
    }
    const bool statusDirty = statusDirty_.exchange(false);
    if (changed.empty() && !statusDirty)
        return;
    auto* doc = getDocument();
    if (doc == nullptr)
        return;
    for (auto* source : doc->getAudioSources())
    {
        if (statusDirty)
        {
            const SourceStatus st = core_->sourceStatus(source->getPersistentID());
            const bool running = st.state == AnalysisState::Queued || st.state == AnalysisState::Reading
                                 || st.state == AnalysisState::Analysing;
            bool& announced = analysing_[source];
            if (running && !announced)
            {
                source->notifyAnalysisProgressStarted();
                announced = true;
            }
            if (running)
                source->notifyAnalysisProgressUpdated(st.progress);
            if (!running && announced)
            {
                source->notifyAnalysisProgressCompleted();
                announced = false;
            }
            bool& notes = notesAnnounced_[source];
            if (st.state == AnalysisState::Ready && !notes)
            {
                source->notifyContentChanged(juce::ARAContentUpdateScopes::notesAreAffected(), true);
                notes = true;
            }
            if (st.state != AnalysisState::Ready)
                notes = false;
        }
        for (auto* mod : source->getAudioModifications<HvdaAudioModification>())
        {
            if (changed.count(mod->registeredId) == 0)
                continue;
            mod->notifyContentChanged(juce::ARAContentUpdateScopes::samplesAreAffected(), true);
            for (auto* region : mod->getPlaybackRegions())
                region->notifyContentChanged(juce::ARAContentUpdateScopes::samplesAreAffected(), true);
        }
    }
}

int HvdaDocumentController::debugEditFirstNotes(float cents)
{
    int n = 0;
    auto* doc = getDocument();
    if (doc == nullptr)
        return 0;
    for (auto* source : doc->getAudioSources())
        for (auto* mod : source->getAudioModifications<HvdaAudioModification>())
        {
            const auto notes = core_->notesFor(mod->registeredId);
            if (notes.empty())
                continue;
            NoteEdit e;
            e.anchor = notes.front().range;
            e.pitchCents = cents;
            EditOp op;
            op.type = OpType::SetNote;
            op.range = e.anchor;
            op.payload = encodeSetNote(e);
            if (core_->applyEdit(mod->registeredId, std::move(op)) != 0)
                ++n;
        }
    return n;
}
} // namespace hvda::plugin

// The static ARA factory for the plugin (IDs pinned in plugin/CMakeLists.txt).
const ARA::ARAFactory* JUCE_CALLTYPE createARAFactory()
{
    return juce::ARADocumentControllerSpecialisation::createARAFactory<hvda::plugin::HvdaDocumentController>();
}
