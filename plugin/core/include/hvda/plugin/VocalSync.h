#pragma once

#include <hvda/align/Lead.h>
#include <hvda/align/Sync.h>
#include <hvda/plugin/CaptureEngine.h>
#include <hvda/plugin/PeerRegistry.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Auto-lead and vocal sync for HVDA Editor for Logic (design: docs/superpowers/specs/2026-12-09-auto-lead-design.md).
// One VocalSync per plug-in instance. Framework-free. Message-thread API plus one worker thread; the audio
// thread is never involved (it only plays the AlignedLayer this class publishes through CaptureEngine).

namespace hvda::plugin
{
/// Per-instance user settings, saved with the plug-in state.
struct SyncSettings
{
    bool enabled = true;      ///< align this track to the lead (the lead itself is never aligned)
    double tightness = 0.85;  ///< 0..1: how far the timing moves toward the lead
    double feel = 0.35;       ///< 0..1: how much of the singer's own looseness is kept
    LeadChoice choice;        ///< Make lead / Auto
};

enum class SyncState
{
    NothingCaptured, ///< this track has not been played yet
    Analysing,       ///< captured, being analysed
    NoPeers,         ///< no other instance seen
    WaitingForLead,  ///< peers exist but none can lead yet (too short / not voiced / not analysed)
    IsLead,          ///< this track is the lead
    Disabled,        ///< "Align to lead" is off
    Waiting,         ///< a lead exists; the alignment starts once its inputs settle
    Running,         ///< aligning now
    Aligned,         ///< an aligned layer is published and valid
    InTime,          ///< already in time with the lead: left alone
    Failed           ///< could not align; `detail` says why
};

struct SyncPeer
{
    std::string key, name;
    bool isSelf = false, isLead = false;
    double score = 0.0;
};

struct SyncStatus
{
    SyncState state = SyncState::NothingCaptured;
    std::string leadKey, leadName;
    bool leadIsManual = false;
    std::string detail; ///< readable reason / progress, never truncated
    int otherPeers = 0;
    double p90ShiftMs = 0.0; ///< how far the alignment moves this vocal (p90), when aligned
    std::vector<SyncPeer> peers; ///< self first
    /// The one line the UI shows: "Aligned to Lead Vox", "Could not align: ...", ...
    std::string line() const;
};

/// Output range [outStart, outEnd) of `an.audio` warped through `map` (source -> output samples), pitch
/// untouched (TD-PSOLA on the analysis' marks). Pure; allocates; render worker only.
AudioBuffer renderWarpedSpan(const AnalysedSource& an, const TimeMap& map, int64_t outStart, int64_t outEnd);

/// The plug-in's saved state: the engine blob (session key, capture references, edits) plus this
/// instance's sync settings. A state saved before sync existed is the bare engine blob; it still loads.
std::vector<uint8_t> wrapPluginState(const std::vector<uint8_t>& engine, const std::vector<uint8_t>& sync);
struct UnwrappedState
{
    bool ok = false; ///< false: a wrapper that does not parse (nothing to restore)
    const uint8_t* engine = nullptr;
    size_t engineSize = 0;
    const uint8_t* sync = nullptr; ///< empty for a legacy blob
    size_t syncSize = 0;
};
/// Views into `data` (valid while it is). Never throws; never reads outside [data, data + size).
UnwrappedState unwrapPluginState(const uint8_t* data, size_t size);

class VocalSync
{
public:
    struct Config
    {
        double settleSeconds = 1.5;     ///< inputs must stay unchanged this long before an alignment starts
        double fastSettleSeconds = 0.4; ///< ... when only Tightness / Feel moved
        double retrySeconds = 5.0;      ///< a failure that may be transient (peer file mid-write) is retried after this
        std::function<double()> now;    ///< unix seconds; default: the system clock
        SyncParams sync;
        std::chrono::milliseconds renderWait{30000}; ///< how long the worker waits for a pending render of edits
        /// Another instance's capture is read only from inside this folder (empty: anywhere; tests only).
        std::filesystem::path capturesRoot;
        /// One overlap longer than this is not aligned (memory and time grow with it).
        double maxWindowSec = 1200.0;
        /// Minimum length of the fade of the shift to nothing at a section edge that has audio beside it.
        double edgeTaperSec = 0.25;
    };

    VocalSync(CaptureEngine& engine, PeerRegistry& peers);
    VocalSync(CaptureEngine& engine, PeerRegistry& peers, Config cfg);
    ~VocalSync(); ///< stops and joins the worker
    VocalSync(const VocalSync&) = delete;
    VocalSync& operator=(const VocalSync&) = delete;

    // ---- message thread ----
    /// Cheap; call from the editor timer (about 20 Hz). Reads the peer snapshot, elects the lead, publishes
    /// this instance's sync fields and starts / cancels work.
    void tick();
    void setSettings(const SyncSettings& s);
    SyncSettings settings() const;
    void setTrackName(const std::string& name);
    /// This track becomes the lead (a manual choice, newest wins on every instance, saved with the state).
    void makeLead();
    /// Back to automatic election.
    void setAuto();

    // ---- any thread ----
    SyncStatus status() const;
    /// Moves whenever the status or the peer list changed (editor polling).
    uint64_t generation() const noexcept { return generation_.load(); }

    // ---- state ----
    std::vector<uint8_t> encodeSettings() const;
    /// False (settings unchanged) for bytes that are not a settings block.
    bool restoreSettings(const uint8_t* data, size_t size);

    /// Tests: ticks until there is no pending or running work, or the timeout expires.
    bool waitUntilIdle(std::chrono::milliseconds timeout);

private:
    struct Job;
    struct IntervalEst;
    struct EstCache;
    void workerLoop();
    void computeStats(const std::shared_ptr<const AnalysedSource>& an, const std::vector<std::pair<int64_t, int64_t>>& spans);
    void runAlign(const Job& job, EstCache& cache);
    double now() const;
    void bump() { generation_.fetch_add(1); }

    CaptureEngine& engine_;
    PeerRegistry& peers_;
    Config cfg_;

    // message-thread state (tick / setters)
    mutable std::mutex mu_;
    SyncSettings settings_;
    std::string trackName_;
    std::string believed_;       ///< last election result (the incumbent we publish)
    std::string statsKeyHex_;
    // desired / requested work
    std::string wantSig_, requestedSig_;
    double wantSince_ = 0.0, retryAt_ = 0.0;
    SyncStatus status_;

    // worker
    std::thread worker_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::unique_ptr<Job> job_;                 ///< a job waiting for the worker
    std::shared_ptr<const AnalysedSource> statsFor_;
    std::vector<std::pair<int64_t, int64_t>> statsSpans_;
    bool statsWanted_ = false, busy_ = false;
    std::atomic<uint64_t> serial_{0};          ///< cancels a running job when it moves
    // results (guarded by mu_)
    const AnalysedSource* statsRequested_ = nullptr; ///< analysis a stats job was queued for
    const AnalysedSource* statsKey_ = nullptr;       ///< analysis the stats below belong to
    std::shared_ptr<const AnalysedSource> statsHold_;
    VocalStats selfStats_;
    bool haveStats_ = false;
    struct Outcome
    {
        std::string sig;
        SyncState state = SyncState::Waiting;
        std::string detail;
        double p90 = 0.0;
        bool retryable = false;
        uint64_t builtEditGen = 0;
        const AnalysedSource* builtFor = nullptr;
        bool layerPublished = false;
    } outcome_;
    std::atomic<uint64_t> generation_{1};
};
} // namespace hvda::plugin
