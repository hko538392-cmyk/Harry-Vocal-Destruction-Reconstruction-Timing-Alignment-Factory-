#pragma once

#include <hvda/engine/Maps.h>
#include <hvda/model/DocumentModel.h>
#include <hvda/model/Edit.h>
#include <hvda/model/SessionState.h>
#include <hvda/persist/SessionMirror.h>
#include <hvda/persist/StateCodec.h>
#include <hvda/plugin/RtSlot.h>
#include <hvda/plugin/SourceAnalysis.h>
#include <hvda/render/RenderCache.h>
#include <hvda/render/RenderScheduler.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

// Framework-free core of the HVDA Editor ARA document controller. The JUCE/ARA classes in
// plugin/editor are thin shells that translate ARA callbacks into the calls below, so everything that
// can go wrong with persistence, analysis and rendering is testable without an ARA host (the ARA
// TestHost cannot be built with the Command Line Tools; see tests/plugin).
//
// No-record rule: a source is read, hashed and analysed in the background as soon as the host enables
// sample access; nothing waits for user action. Progress is reported per source (every playback region
// of a source shows that source's progress).
//
// Threading. All model state is guarded by one mutex (never taken on the audio thread). The audio
// thread only touches ModHandle::render (an RtSlot). Analysis runs on `analysisWorkers` threads; all
// renders of all modifications share ONE RenderPool of `renderWorkers` threads. Sources are read into
// one shared immutable buffer per source; every modification of that source renders from (and falls
// back to) that buffer without copying it. Positions are source samples (identity TimeMap in M1).

namespace hvda::plugin
{
/// Host sample access for one audio source (the ARA shell wraps juce::ARAAudioSourceReader; tests use
/// a fake). Called only from analysis workers, one call at a time per source, and never after
/// ControllerCore::sampleAccessChanged(id, false, ...) has returned.
class SourceReader
{
public:
    virtual ~SourceReader() = default;
    /// Reads `n` frames starting at `start` into planar out[0..channels). False on failure.
    virtual bool read(int64_t start, int64_t n, float* const* out, int channels) = 0;
};

struct SourceDesc
{
    std::string persistentId;
    double sampleRate = 48000.0;
    int channels = 1;
    int64_t length = 0;
};

enum class AnalysisState
{
    WaitingForAccess, ///< no sample access yet (or it was withdrawn mid-read)
    Queued,
    Reading,
    Analysing,
    Ready,
    Failed
};

struct SourceStatus
{
    AnalysisState state = AnalysisState::WaitingForAccess;
    float progress = 0.0f;
    bool audioLoaded = false;
    bool hashKnown = false;
    bool hashMismatch = false;
    uint64_t loads = 0; ///< completed sample reads of this source (re-requests count)
};

/// Why a mirror recovery is being offered. Flags.
enum RecoveryReason : uint32_t
{
    kRecoveryNone = 0,
    kRecoveryDecodeFailed = 1u << 0, ///< host blob did not decode (checksum, truncation, malformed, future)
    kRecoveryMirrorNewer = 1u << 1,  ///< the crash mirror holds a newer revision than the host blob
    kRecoveryHashMismatch = 1u << 2  ///< a source's content differs from the hash stored in the blob
};

struct RestoreReport
{
    DecodeStatus status = DecodeStatus::Truncated;
    bool applied = false;          ///< the blob's edits were applied
    bool recoveryAvailable = false; ///< ControllerCore::recoveryAvailable() after this restore
    uint32_t reasons = kRecoveryNone;
    size_t modificationsRestored = 0;
};

/// Archive-ID remapping for restore: archived persistent id -> id of the live object to restore into,
/// or nullopt when that object is not to be restored (ARA restore filter).
struct RestoreMapping
{
    std::function<std::optional<std::string>(const std::string&)> modification;
    std::function<std::optional<std::string>(const std::string&)> source;
    /// The host passed an ARA restore filter (e.g. importing regions from another project): the blob's
    /// session key is not adopted, since it identifies the other project's crash mirror.
    bool filtered = false;
};

/// What a render job sees (the default RenderFn renders with renderUnit over `inputs`).
struct RenderJobInputs
{
    const AnalysedSource* source = nullptr;
    PitchMap pitch;
};
using RenderOverride = std::function<void(const RenderJobInputs&, const RenderRegion&, AudioBuffer&)>;

/// Per-modification render state published to the audio thread.
struct ModRender
{
    std::shared_ptr<const AudioBuffer> audio;          ///< the source's shared samples
    std::shared_ptr<const AnalysedSource> analysis;    ///< null until analysed
    std::unique_ptr<RenderCache> cache;
    std::mutex inputsMu;                               ///< guards pitch (RenderFn vs writers)
    std::shared_ptr<const PitchMap> pitch;
    std::unique_ptr<RenderScheduler> scheduler;        ///< declared last: destroyed (joined) first
    ~ModRender();
};

/// One modification as the audio thread sees it. Lives as long as the ARA modification (and keeps its
/// identity across persistent-id changes: the core renames it in place).
class ModHandle
{
public:
    ModHandle(std::string id, std::string sourceId) : id_(std::move(id)), sourceId_(std::move(sourceId)) {}
    /// The ids change only in ControllerCore::rekeySource / rekeyModification (host / message thread):
    /// read them on that thread, never on the audio thread.
    const std::string& id() const noexcept { return id_; }
    const std::string& sourceId() const noexcept { return sourceId_; }

    /// Audio thread: pins the current render state (null until the source's samples are loaded).
    RtSlot<ModRender>::Guard acquire() const noexcept { return render_.acquire(); }

    /// Per-modification mute / solo (editor track headers), realtime playback only. Audible when not muted
    /// and not silenced by a solo within the setting editor's scope (see ControllerCore::setTrackSolo).
    /// Any thread; the audio thread only loads.
    bool muted() const noexcept { return muted_.load(std::memory_order_relaxed); }
    bool soloed() const noexcept { return solo_.load(std::memory_order_relaxed); }
    bool audible() const noexcept { return !muted() && !silenced_.load(std::memory_order_relaxed); }

private:
    friend class ControllerCore;
    std::string id_, sourceId_; ///< guarded by the core's mutex for writes (message thread only)
    RtSlot<ModRender> render_;
    std::atomic<bool> muted_{false}, solo_{false}, silenced_{false};
};

class ControllerCore
{
public:
    struct Config
    {
        /// Crash mirror root (empty: no mirror). fs / clock default to POSIX / steady when null.
        std::filesystem::path mirrorRoot;
        FileSystem* fs = nullptr;
        const Clock* clock = nullptr;
        std::chrono::milliseconds mirrorDebounce{250};
        int renderWorkers = 4;
        int analysisWorkers = 2;
        int64_t readChunkFrames = 1 << 16;
        /// Replaces renderUnit (tests: slow or instrumented renders).
        RenderOverride renderOverride;
        /// Called from any thread (analysis worker or caller) after a source's status / progress changed.
        /// The core holds no lock while calling it.
        std::function<void(const std::string& sourceId)> onSourceStatus;
        /// Called (no lock held) after an edit / undo / redo / restore changed a modification's audio.
        std::function<void(const std::string& modId)> onModificationChanged;
        /// Content hashes of sources are stored in, and checked against, the host blob (ARA). The capture
        /// plug-in turns this off: its single source grows with every pass, so a hash would always differ.
        bool sourceHashes = true;
    };

    explicit ControllerCore(Config cfg);
    ~ControllerCore();
    ControllerCore(const ControllerCore&) = delete;
    ControllerCore& operator=(const ControllerCore&) = delete;

    // ---- ARA model (host / message thread) ----
    /// Registers a source, or updates the description of a known one (no re-read: see sourceContentChanged).
    void sourceCreated(const SourceDesc& desc);
    /// The host changed a source's persistent id: the source, its loaded samples and analysis, its
    /// modifications, their groups and every later store follow the new id. False if `from` is unknown
    /// or `to` is taken.
    bool rekeySource(const std::string& from, const std::string& to);
    void sourceDestroyed(const std::string& sourceId);
    /// willEnableAudioSourceSamplesAccess(enable = false) / didEnable(true). Enabling queues the
    /// background read + hash + analysis when the source is not loaded yet (No-record rule).
    /// Disabling returns only once no read of this source is in progress.
    void sampleAccessChanged(const std::string& sourceId, bool enabled, std::shared_ptr<SourceReader> reader);
    /// The host changed the source's samples (#30): the loaded copy and analysis are dropped (affected
    /// modifications play silence instead of stale audio), the hash expectation is cleared, and the
    /// source is re-read as soon as sample access allows.
    void sourceContentChanged(const std::string& sourceId);
    /// Host or user asked for (re-)analysis: queues it if not loaded/analysed.
    void requestAnalysis(const std::string& sourceId);
    /// Re-reads and re-analyses a loaded source WITHOUT dropping what plays meanwhile (capture plug-in:
    /// the capture grew or changed). Unlike sourceContentChanged, the current samples, analysis and
    /// renders stay published until the new analysis replaces them; edits rebind to the new notes. A
    /// request while a read is running queues one more. Never used by the ARA shell.
    void refreshSource(const std::string& sourceId);

    std::shared_ptr<ModHandle> modificationCreated(const std::string& modId, const std::string& sourceId,
                                                   const std::optional<std::string>& cloneOf);
    void modificationDestroyed(const std::string& modId);
    /// The host changed a modification's persistent id: its handle, group and edits follow. False if
    /// `from` is unknown or `to` is taken.
    bool rekeyModification(const std::string& from, const std::string& to);

    // ---- edits (editor, debug hook) ----
    /// Appends `op` to the modification's (shared) edit list; re-renders the affected spans of every
    /// modification sharing it. Returns the op's seq, 0 for an unknown modification.
    uint64_t applyEdit(const std::string& modId, EditOp op);
    bool undo(const std::string& modId);
    bool redo(const std::string& modId);
    /// ARA isAudioModificationPreservingAudioSourceSignal: true while the modification has no edits.
    /// Not reachable through JUCE (8.0.17, 9.0.7): ARADocumentControllerSpecialisation does not forward
    /// doIsAudioModificationPreservingAudioSourceSignal, so hosts see JUCE's default (false). Kept for
    /// when JUCE exposes it (task-14 ruling).
    bool isPreservingSourceSignal(const std::string& modId) const;

    // ---- persistence ----
    /// Encodes the modifications accepted by `includeModification` (all when null). Never depends on an
    /// editor; holds the model lock only for the snapshot.
    std::vector<uint8_t> store(const std::function<bool(const std::string&)>& includeModification = {});
    /// Restores a host blob. Never computes content hashes (they are compared once the background read
    /// computes them). On decode failure, a newer mirror revision or a hash mismatch, live edits are KEPT
    /// (never dropped) and recoveryAvailable() becomes true.
    RestoreReport restore(const uint8_t* data, size_t size, const RestoreMapping& mapping);
    bool recoveryAvailable() const;
    uint32_t recoveryReasons() const;
    /// True when a mirror state is on offer to accept (recoveryAvailable() may be true without one: an
    /// unreadable blob or a changed source offers nothing to restore).
    bool hasRecoveryCandidate() const;
    /// The mirror state on offer (captured at restore time, so later mirror writes cannot lose it).
    std::optional<SessionState> recoveryCandidate() const;
    /// Applies the recovery candidate through the same archive-id mapping as the restore that offered
    /// it, then clears the offer. False (offer kept) if there is none or none of its modifications maps
    /// to a live one. Accepting or dismissing raises the revision past the mirror's, so the same mirror
    /// state is not offered again once the document is saved.
    bool acceptRecovery();
    void dismissRecovery();
    /// HVDA_DEBUG_CORRUPT_NEXT_STORE: the next store() flips one payload byte (checksum then fails).
    void corruptNextStore();

    /// Message-thread timer: feeds the crash mirror and frees retired render state.
    void tick();
    /// Writes any pending mirror state now (session end).
    void flushMirror();

    // ---- queries ----
    SourceStatus sourceStatus(const std::string& sourceId) const;
    std::vector<CrudeNote> notesFor(const std::string& modId) const;
    std::optional<SessionState> snapshot() const;
    uint64_t revision() const;
    size_t modificationCount() const;
    std::optional<std::array<uint8_t, 16>> sessionKey() const;
    /// Sets the session key (crash-mirror key) up front; a source-hash key is then never derived. A
    /// restore still adopts the blob's key. Used by the capture plug-in (a random key per session).
    void setSessionKey(const std::array<uint8_t, 16>& key);
    /// Opaque adapter data stored with the edits (SessionState::sessionBlob): the capture plug-in keeps its
    /// capture references here. Empty unless set (the ARA shell never sets it). restore() adopts the
    /// blob's (unless filtered).
    void setSessionBlob(std::vector<uint8_t> blob);
    std::vector<uint8_t> sessionBlob() const;
    RenderPool& renderPool() noexcept { return *pool_; }

    // ---- rendering ----
    /// Offline bounce (isNonRealtime): waits until the modification's source is loaded and, if it has
    /// edits, analysed, then until no render overlaps [s, e) (source samples). False on timeout or a
    /// failed render. Never call from a realtime audio thread.
    bool waitForRender(const ModHandle& mod, int64_t s, int64_t e, std::chrono::milliseconds timeout);
    /// Offline bounces whose wait failed or timed out (the block was rendered with whatever was ready).
    /// Readable by the UI; any thread.
    void noteOfflineRenderFailure() noexcept { offlineFailures_.fetch_add(1); }
    uint64_t offlineRenderFailures() const noexcept { return offlineFailures_.load(); }
    // ---- editor UI queries (message thread; the render reads are safe from any thread) ----
    /// Bumped (any thread) whenever a source's status / progress or a modification's audio changed:
    /// the editor polls it on its timer and refreshes only when it moved. Never blocks.
    uint64_t uiGeneration() const noexcept { return uiGeneration_.load(); }
    /// Bumped (any thread) whenever an edit, undo, redo or restore changed what a modification renders.
    /// Anything derived from a render (the aligned vocal layer) is valid only for the generation it was built at.
    uint64_t editGeneration() const noexcept { return editGen_.load(); }
    /// The immutable analysis of the modification's source (null until analysed).
    std::shared_ptr<const AnalysedSource> analysisFor(const std::string& modId) const;
    /// What the editor shows of a modification's edit list.
    struct EditSnapshot
    {
        uint64_t revision = 0;
        std::vector<NoteEdit> noteEdits; ///< current SetNote edits, one per anchor
        bool canUndo = false, canRedo = false;
    };
    EditSnapshot editSnapshot(const std::string& modId) const;
    /// Mono mix of the modification's last good render (original where never rendered) for source
    /// samples [start, start + n). False for an unknown modification or one with no audio yet.
    bool readOutputMono(const std::string& modId, int64_t start, int n, float* dst) const;
    /// True while a render of the modification is queued or running (its output is about to change).
    bool renderPending(const std::string& modId) const;
    void setTrackMute(const std::string& modId, bool on);
    /// Solo is scoped per editor. Each open editor registers the modifications it shows (a mix session);
    /// while any modification of a scope is soloed, the others IN THAT SCOPE are silenced, never ones
    /// outside every scope that holds a solo.
    uint64_t openMixSession();
    /// The editor's scope changed: silencing is recomputed from all open scopes.
    void setMixScope(uint64_t session, const std::vector<std::string>& scope);
    /// The editor closed: its scope goes away and the mute / solo of `touched` (what it set) are cleared;
    /// whatever another editor's solo still silences stays silenced.
    void closeMixSession(uint64_t session, const std::vector<std::string>& touched);
    void setTrackSolo(const std::string& modId, bool on);
    bool trackMuted(const std::string& modId) const;
    bool trackSoloed(const std::string& modId) const;

    /// A/B audition (editor renderer): while set, playback reads the original samples.
    void setAuditionOriginal(bool on) noexcept { auditionOriginal_.store(on); }
    bool auditionOriginal() const noexcept { return auditionOriginal_.load(); }
    /// Tests: blocks until no analysis job is queued or running (or the timeout expires).
    bool waitForAnalysisIdle(std::chrono::milliseconds timeout);

private:
    struct Source
    {
        SourceDesc desc;
        std::mutex readerMu; ///< held by a worker for each read call
        std::shared_ptr<SourceReader> reader; ///< guarded by readerMu
        std::atomic<uint64_t> gen{0};          ///< bumped on content change / destroy: cancels jobs
        std::atomic<float> progress{0.0f};
        std::atomic<bool> readable{false}; ///< cleared before a withdrawal waits on readerMu: no new read starts
        AnalysisState state = AnalysisState::WaitingForAccess;
        bool hasReader = false, queued = false, running = false, requeue = false;
        std::atomic<bool> destroyed{false}; ///< written under mu_; read lock-free by a running job's cancel check
        std::shared_ptr<const AudioBuffer> audio;
        std::shared_ptr<const AnalysedSource> analysis;
        std::optional<ContentHash> hash, expectedHash;
        bool hashMismatch = false;
        uint64_t loads = 0;
        bool keepWhileRefreshing = false; ///< refreshSource(): keep the old audio + analysis until replaced
    };

    void requestLocked(const std::shared_ptr<Source>& s);
    void analysisLoop();
    void runJob(const std::string& sourceId);
    void publishRenderLocked(ModHandle& h, const std::shared_ptr<Source>& s);
    void refreshModLocked(const std::string& modId, int64_t a, int64_t b, bool whole);
    void refreshGroupLocked(const std::string& modId, int64_t a, int64_t b, bool whole);
    std::shared_ptr<const PitchMap> pitchMapLocked(const std::string& modId, const AnalysedSource& an) const;
    void updateSessionKeyLocked();
    /// After an unreadable host blob the session key is only known once the sources are hashed: then (never
    /// holding the lock across disk I/O, and before any mirror write) looks up the crash mirror and offers it.
    void resolveMirrorLookup();
    void recomputeSilencedLocked();
    std::map<uint64_t, std::vector<std::string>> mixScopes_; ///< guarded by mu_
    uint64_t nextMixSession_ = 0;
    void notifySource(const std::string& id) const;
    void notifyMod(const std::string& id) const;
    void reclaimAll();
    std::optional<SessionState> snapshotLocked(const std::function<bool(const std::string&)>& include) const;
    std::optional<SessionState> takeMirrorSnapshotLocked(); ///< the state to mirror, if it has unmirrored changes

    Config cfg_;
    std::unique_ptr<FileSystem> ownFs_;
    std::unique_ptr<Clock> ownClock_;
    std::unique_ptr<SessionMirror> mirror_;
    std::unique_ptr<RenderPool> pool_;

    mutable std::mutex mu_;
    std::condition_variable stateCv_;
    mutable DocumentModel model_; ///< editsFor() is non-const; reads under mu_ only
    std::map<std::string, std::shared_ptr<Source>> sources_;
    std::map<std::string, std::shared_ptr<ModHandle>> mods_;
    std::optional<std::array<uint8_t, 16>> sessionKey_;
    std::vector<uint8_t> sessionBlob_;
    uint32_t recoveryReasons_ = kRecoveryNone;
    std::optional<SessionState> recoveryCandidate_;
    /// The archive-id mapping of the restore that captured recoveryCandidate_, materialised then (the
    /// host's restore filter is gone afterwards): archived id -> live id, mapped ids only.
    std::map<std::string, std::string> recoveryModMap_, recoverySrcMap_;
    uint64_t recoveryRevision_ = 0; ///< the mirror revision on offer
    std::atomic<uint64_t> offlineFailures_{0};
    bool corruptNextStore_ = false;
    bool mirrorDirty_ = false;
    bool mirrorLookupPending_ = false; ///< see resolveMirrorLookup()
    std::atomic<bool> auditionOriginal_{false};
    mutable std::atomic<uint64_t> uiGeneration_{1};
    std::atomic<uint64_t> editGen_{1};

    std::deque<std::string> queue_;
    std::condition_variable queueCv_;
    int activeJobs_ = 0;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
};
} // namespace hvda::plugin
