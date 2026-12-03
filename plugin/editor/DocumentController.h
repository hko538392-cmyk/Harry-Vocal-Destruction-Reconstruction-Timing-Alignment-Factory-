#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <hvda/plugin/ControllerCore.h>

#include <atomic>
#include <memory>
#include <optional>
#include <set>
#include <string>

// HVDA Editor ARA document controller: a thin shell over hvda::plugin::ControllerCore (which owns the
// DocumentModel, persistence, background analysis and the shared render pool). Every ARA callback is
// translated to a core call keyed by ARA persistent IDs; nothing here holds model state of its own.

namespace hvda::plugin
{
/// ARA audio modification carrying the core's per-modification handle (what the playback renderer
/// reads on the audio thread). The handle is attached once the host has set the persistent ID.
class HvdaAudioModification : public juce::ARAAudioModification
{
public:
    HvdaAudioModification(juce::ARAAudioSource* source, ARA::ARAAudioModificationHostRef hostRef,
                          const juce::ARAAudioModification* cloneOf)
        : juce::ARAAudioModification(source, hostRef, cloneOf)
    {
        if (cloneOf != nullptr)
            clonedFrom = std::string(cloneOf->getPersistentID());
    }

    std::shared_ptr<ModHandle> handle;      ///< set on the message thread before any renderer sees it
    std::optional<std::string> clonedFrom; ///< persistent ID of the modification this was cloned from
    std::string registeredId;              ///< the ID the core knows this modification by
};

class HvdaDocumentController : public juce::ARADocumentControllerSpecialisation, private juce::Timer
{
public:
    HvdaDocumentController(const ARA::PlugIn::PlugInEntry* entry, const ARA::ARADocumentControllerHostInstance* instance);
    ~HvdaDocumentController() override;

    ControllerCore& core() noexcept { return *core_; }

    /// Processing lock: model edits take it for writing (between willBeginEditing / didEndEditing);
    /// renderers try-lock it for reading and render silence when they cannot get it.
    juce::ReadWriteLock& processingLock() noexcept { return processingLock_; }

    /// Debug hook for host testing (HVDA_DEBUG_HOOKS builds expose it in the editor): +100 cents on the
    /// first analysed note of every modification. Returns how many edits were made.
    int debugEditFirstNotes(float cents);

    static HvdaDocumentController* from(ARA::PlugIn::DocumentController* dc)
    {
        return getSpecialisedDocumentController<HvdaDocumentController>(dc);
    }

protected:
    // ---- model graph ----
    juce::ARAAudioModification* doCreateAudioModification(juce::ARAAudioSource* audioSource,
                                                          ARA::ARAAudioModificationHostRef hostRef,
                                                          const juce::ARAAudioModification* cloneOf) noexcept override;
    void willBeginEditing(juce::ARADocument*) override;
    void didEndEditing(juce::ARADocument*) override;
    void didAddAudioSourceToDocument(juce::ARADocument*, juce::ARAAudioSource* source) override;
    void willDestroyAudioSource(juce::ARAAudioSource* source) override;
    void didUpdateAudioSourceProperties(juce::ARAAudioSource* source) override;
    void willEnableAudioSourceSamplesAccess(juce::ARAAudioSource* source, bool enable) override;
    void didEnableAudioSourceSamplesAccess(juce::ARAAudioSource* source, bool enable) override;
    void doUpdateAudioSourceContent(juce::ARAAudioSource* source, juce::ARAContentUpdateScopes scopeFlags) override;
    void didAddAudioModificationToAudioSource(juce::ARAAudioSource*, juce::ARAAudioModification* mod) override;
    void willDestroyAudioModification(juce::ARAAudioModification* mod) override;

    // ---- persistence ----
    bool doRestoreObjectsFromStream(juce::ARAInputStream& input, const juce::ARARestoreObjectsFilter* filter) noexcept override;
    bool doStoreObjectsToStream(juce::ARAOutputStream& output, const juce::ARAStoreObjectsFilter* filter) noexcept override;

    // ---- content (notes) and analysis ----
    bool doIsAudioSourceContentAvailable(const ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type) override;
    ARA::ARAContentGrade doGetAudioSourceContentGrade(const ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type) override;
    ARA::PlugIn::ContentReader* doCreateAudioSourceContentReader(ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type,
                                                                 const ARA::ARAContentTimeRange* range) override;
    bool doIsAudioSourceContentAnalysisIncomplete(const ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type) override;
    void doRequestAudioSourceContentAnalysis(ARA::PlugIn::AudioSource* audioSource,
                                             std::vector<ARA::ARAContentType> const& contentTypes) override;

    // ---- instance roles ----
    juce::ARAPlaybackRenderer* doCreatePlaybackRenderer() noexcept override;
    juce::ARAEditorRenderer* doCreateEditorRenderer() noexcept override;
    juce::ARAEditorView* doCreateEditorView() noexcept override;

private:
    void timerCallback() override;
    void registerSource(juce::ARAAudioSource* source);
    void registerModification(HvdaAudioModification* mod);

    std::unique_ptr<ControllerCore> core_;
    juce::ReadWriteLock processingLock_;
    std::atomic<bool> statusDirty_{true};
    std::mutex changedMu_;
    std::set<std::string> changedMods_; ///< modifications whose audio changed (host notified on the timer)
    /// Per audio source: whether we told the host an analysis is running (keeps start/complete balanced).
    std::map<juce::ARAAudioSource*, bool> analysing_;
    std::map<juce::ARAAudioSource*, bool> notesAnnounced_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HvdaDocumentController)
};
} // namespace hvda::plugin
