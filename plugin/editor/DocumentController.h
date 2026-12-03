#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <hvda/plugin/AraShellAdapter.h>
#include <hvda/plugin/ControllerCore.h>

#include <atomic>
#include <memory>
#include <optional>
#include <set>
#include <string>

// HVDA Editor ARA document controller: a thin shell over hvda::plugin::ControllerCore (which owns the
// DocumentModel, persistence, background analysis and the shared render pool). Every model-graph
// callback is forwarded unchanged to hvda::plugin::AraShellAdapter, which owns the ARA ordering rules
// (clones get no didAdd in ARA 2.2; persistent ids may change) and is tested by replaying ARA call
// sequences (tests/plugin/shell_lifecycle_test.cpp).

namespace hvda::plugin
{
/// ARA audio modification carrying the core's per-modification handle (what the playback renderer
/// reads on the audio thread). Both fields mirror AraShellAdapter and are written on the message thread
/// inside the host's editing cycle (processing lock held for writing).
class HvdaAudioModification : public juce::ARAAudioModification
{
public:
    using juce::ARAAudioModification::ARAAudioModification;

    std::shared_ptr<ModHandle> handle; ///< null until registered (first callback carrying the persistent id)
    std::string registeredId;          ///< the id the core knows this modification by (follows id changes)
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
    void didUpdateAudioModificationProperties(juce::ARAAudioModification* mod) override;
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
    void syncModification(juce::ARAAudioModification* mod);
    std::string sourceId(const ARA::PlugIn::AudioSource* source) const;

    std::unique_ptr<ControllerCore> core_;
    std::unique_ptr<AraShellAdapter> ara_;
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
