#pragma once

#include <hvda/plugin/ControllerCore.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

// The ARA model-graph lifecycle of the HVDA Editor document controller, framework-free. The JUCE
// shell (plugin/editor/DocumentController.cpp) forwards each ARA callback here unchanged, keyed by the
// ARA object's address, so the ordering rules below are testable by replaying ARA SDK call sequences
// (tests/plugin/shell_lifecycle_test.cpp) without an ARA host.
//
// ARA SDK 2.2 call orders this handles (ARA_Library/PlugIn/ARAPlug.cpp):
//   createAudioSource:        doCreate, willUpdate/didUpdateAudioSourceProperties, didAddAudioSourceToDocument
//   updateAudioSourceProperties: willUpdate/didUpdateAudioSourceProperties (persistent id may change)
//   createAudioModification:  doCreate, willUpdate/didUpdateAudioModificationProperties,
//                             didAddAudioModificationToAudioSource
//   cloneAudioModification:   doCreate(cloneOf), willUpdate/didUpdateAudioModificationProperties
//                             -- and NO didAddAudioModificationToAudioSource
//   updateAudioModificationProperties: willUpdate/didUpdateAudioModificationProperties (id may change)
// So objects are registered with the core at the first callback that carries their persistent id,
// whichever it is, and a later id change rekeys them in the core (edits, groups and stores follow).

namespace hvda::plugin
{
class AraShellAdapter
{
public:
    using Key = const void*;
    using ReaderFactory = std::function<std::shared_ptr<SourceReader>()>;

    explicit AraShellAdapter(ControllerCore& core) : core_(core) {}

    // ---- audio sources ----
    /// didUpdateAudioSourceProperties. Registers an unknown source. For a known one: a changed
    /// persistent id rekeys it; a changed sample rate, channel count or length is a content change
    /// (re-read and re-analysed); anything else (name, colour) changes nothing.
    void sourcePropertiesUpdated(Key source, const SourceDesc& desc, bool accessEnabled, const ReaderFactory& reader);
    /// didAddAudioSourceToDocument (registers it if the properties callback has not).
    void sourceAdded(Key source, const SourceDesc& desc, bool accessEnabled, const ReaderFactory& reader);
    void sourceWillDestroy(Key source);
    /// willEnableAudioSourceSamplesAccess(false): returns once no read is in flight.
    void sourceAccessWillDisable(Key source);
    /// didEnableAudioSourceSamplesAccess(true): No-record rule, this alone starts read + analysis.
    void sourceAccessEnabled(Key source, const ReaderFactory& reader);
    /// doUpdateAudioSourceContent with samples affected.
    void sourceSamplesChanged(Key source, bool accessEnabled, const ReaderFactory& reader);
    /// The id the core knows the source by ("" when unregistered).
    std::string sourceId(Key source) const;

    // ---- audio modifications ----
    /// doCreateAudioModification (no persistent id yet). `cloneOf` is null unless cloned.
    void modificationCreated(Key mod, Key source, Key cloneOf);
    /// didUpdateAudioModificationProperties: registers (the only registration point for clones) or,
    /// once registered, rekeys on a persistent-id change.
    void modificationPropertiesUpdated(Key mod, const std::string& persistentId);
    /// didAddAudioModificationToAudioSource (registers it if the properties callback has not).
    void modificationAdded(Key mod, const std::string& persistentId);
    void modificationWillDestroy(Key mod);
    std::string modificationId(Key mod) const;
    /// The core's handle once registered (stable across id changes), else null.
    std::shared_ptr<ModHandle> handle(Key mod) const;

private:
    struct SourceRec
    {
        std::string id;
        SourceDesc desc;
    };
    struct ModRec
    {
        Key source = nullptr;
        std::optional<std::string> clonedFrom; ///< the original's core id, captured at creation
        std::string id;                        ///< empty until registered
        std::shared_ptr<ModHandle> handle;
    };
    void registerSource(Key source, const SourceDesc& desc, bool accessEnabled, const ReaderFactory& reader);
    void registerOrRekeyMod(Key mod, const std::string& persistentId);

    ControllerCore& core_;
    std::map<Key, SourceRec> sources_;
    std::map<Key, ModRec> mods_;
};
} // namespace hvda::plugin
