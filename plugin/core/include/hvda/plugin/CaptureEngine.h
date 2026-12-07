#pragma once

#include <hvda/plugin/CaptureStore.h>
#include <hvda/plugin/ControllerCore.h>
#include <hvda/plugin/RtSlot.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <pthread.h>

// HVDA Editor for Logic: the capture-backed adapter (the non-ARA counterpart of AraShellAdapter).
// Framework-free; the JUCE shell (plugin/logic) only forwards processBlock / state / timer calls here.
//
// Native Logic hosts AUs out of process and without ARA, so the plug-in cannot read the track. Instead
// (No-record rule, amended for this plug-in): it arms itself on insert and captures whatever it hears
// while the host plays, placed on the timeline by the host playhead. One playback pass is the whole
// setup; every pass merges into the store, so playing another section adds to it.
//
// The whole capture is ONE ControllerCore source (kSourceId, one modification kModId) whose sample t is
// timeline sample t (identity time map, origin 0). Edits are therefore anchored in timeline samples, so a
// growing capture never moves them, and re-analysis rebinds them by the existing rules.
//
// Data flow.
//   audio thread   process(): copies each playing block into a preallocated SPSC FIFO (never blocks,
//                  never allocates, never locks; a full FIFO drops the block and counts it), then, for
//                  timeline spans that are captured AND analysed in the core's current copy, overwrites
//                  the output with the RenderCache (processed audio; unedited spans are the captured
//                  samples). Elsewhere the live input passes through. Latency 0: the output comes from the
//                  timeline, not from the input.
//   capture worker drains the FIFO and confirms runs (a run is committed only once it has played
//                  contiguously for confirmSeconds, so scrubs and stutters never reach the store), writes
//                  the store, compares already-captured spans with the live input (change detection) and
//                  asks the core to re-read + re-analyse (ControllerCore::refreshSource) after
//                  refreshSeconds of new audio, once capture idles (every stop) and after a change.
//   core workers   read the store through a SourceReader, analyse, render edits.
//
// Which spans play processed audio is a PlaybackMap published to the audio thread through an RtSlot. It
// is tied to the exact sample buffer the core analysed (the map holds that buffer): the reader records
// the coverage at the moment each core read starts, and only that coverage (minus spans that changed
// since) becomes playable once the core publishes the analysis of that very buffer.

namespace hvda::plugin
{
class CaptureFifo;

/// A std::mutex that counts lock attempts made by the thread currently inside an RtScope on it (the
/// audio-thread no-lock test). No thread_local (its first touch can allocate on macOS).
class CheckedMutex
{
public:
    void lock()
    {
        noteAttempt();
        m_.lock();
    }
    bool try_lock()
    {
        noteAttempt();
        return m_.try_lock();
    }
    void unlock() { m_.unlock(); }
    long rtLockAttempts() const noexcept { return attempts_.load(); }

private:
    friend class RtScope;
    void noteAttempt() noexcept
    {
        const pthread_t rt = rt_.load();
        if (rt != nullptr && pthread_equal(rt, pthread_self()))
            attempts_.fetch_add(1);
    }
    std::mutex m_;
    std::atomic<pthread_t> rt_{nullptr};
    std::atomic<long> attempts_{0};
};

/// Marks the calling thread as the audio thread of `m` for the scope's lifetime.
class RtScope
{
public:
    explicit RtScope(CheckedMutex& m) noexcept : m_(m) { m_.rt_.store(pthread_self()); }
    ~RtScope() { m_.rt_.store(nullptr); }
    RtScope(const RtScope&) = delete;
    RtScope& operator=(const RtScope&) = delete;

private:
    CheckedMutex& m_;
};

/// Host transport for one block (juce::AudioPlayHead::PositionInfo in the shell).
struct CaptureTransport
{
    bool playing = false;
    bool hasPosition = false;
    int64_t timeInSamples = 0; ///< timeline sample of the block's first frame
};

enum class SpanState
{
    Captured,  ///< captured, not yet handed to the core
    Analysing, ///< handed to the core; being read / analysed
    Ready,     ///< analysed: plays processed audio, notes shown
    Changed    ///< the live input differed from the capture: re-captured, re-analysis pending
};

struct CaptureSpan
{
    int64_t start = 0, end = 0; ///< timeline samples
    SpanState state = SpanState::Captured;
};

struct CaptureStatus
{
    bool captured = false;     ///< any span captured (false: armed, the next playback captures)
    bool filesMissing = false; ///< restored capture refs whose audio is gone (re-captured on play; edits kept)
    bool rateMismatch = false; ///< host rate differs from the capture's (no capture / processing)
    bool storeFailed = false;  ///< the capture file could not be written
    bool forked = false;       ///< the session was in use by another instance and was copied
    double sampleRate = 0.0;
    std::vector<CaptureSpan> spans;
    AnalysisState analysis = AnalysisState::WaitingForAccess;
    float progress = 0.0f;
    uint64_t droppedBlocks = 0; ///< realtime blocks lost to a full FIFO (captured on a later pass)
    uint64_t changes = 0;       ///< blocks whose live input differed from the capture
    std::string captureDir;
};

/// Persisted capture references (carried in the ControllerCore session blob). Never audio.
struct CaptureManifest
{
    double sampleRate = 0.0;
    int channels = 0;
    IntervalSet coverage;
    std::vector<uint8_t> encode() const;
    static bool decode(const std::vector<uint8_t>& bytes, CaptureManifest& out);
};

class CaptureEngine
{
public:
    static constexpr const char* kSourceId = "hvda.logic.capture";
    static constexpr const char* kModId = "hvda.logic.capture.take";
    static constexpr int kMaxChannels = 8;

    struct Config
    {
        std::filesystem::path capturesRoot; ///< <root>/<session-key-hex>/capture.wav (empty: defaultCapturesRoot())
        std::filesystem::path mirrorRoot;   ///< crash mirror root; empty: none
        int renderWorkers = 2;
        int analysisWorkers = 1;
        RenderOverride renderOverride;
        double confirmSeconds = 0.1;      ///< contiguous play needed before a run is committed
        double refreshSeconds = 4.0;      ///< re-analyse after this much newly captured audio (or 1/8 of the capture)
        double idleRefreshSeconds = 0.25; ///< ... or once capture has been idle this long
        double fifoSeconds = 8.0;
        double maxTimelineSeconds = 20.0 * 60.0; ///< nothing past this is captured (memory bound)
        /// Change detection: a block of live input differs from the capture when the RMS of the difference
        /// exceeds max(toleranceAbs, toleranceRel * RMS of the capture). Float noise stays far below.
        float toleranceAbs = 1.0e-4f; ///< -80 dBFS
        float toleranceRel = 1.0e-3f; ///< -60 dB relative
        std::chrono::milliseconds offlineTimeout{60000};
    };

    static std::filesystem::path defaultCapturesRoot(); ///< <real home>/Music/HVDA/Captures

    explicit CaptureEngine(Config cfg);
    ~CaptureEngine();
    CaptureEngine(const CaptureEngine&) = delete;
    CaptureEngine& operator=(const CaptureEngine&) = delete;

    ControllerCore& core() noexcept { return *core_; }
    const std::shared_ptr<ModHandle>& handle() const noexcept { return handle_; }

    // ---- host (never concurrent with process()) ----
    void prepare(double sampleRate, int maxBlock, int channels);

    /// Audio thread. `io` holds the live input on entry and the output on return (in place). Realtime:
    /// no allocation, no locks, no waiting. Offline (bounce): waits for pending analysis / renders of the
    /// block's captured spans (bounded by offlineTimeout), like the ARA version's offline rule.
    void process(float* const* io, int channels, int n, const CaptureTransport& t, bool realtime) noexcept;

    // ---- persistence (any non-audio thread) ----
    /// Edits + session key + capture references (never audio).
    std::vector<uint8_t> getState();
    /// Restores edits + capture refs. A missing / truncated capture keeps every edit, drops only the
    /// missing coverage (re-captured on the next pass) and sets CaptureStatus::filesMissing.
    RestoreReport setState(const uint8_t* data, size_t size);

    // ---- message thread ----
    void tick();
    /// Hands everything captured but not yet analysed (new or changed) to the core now, without waiting
    /// for refreshSeconds / the idle delay.
    void requestReanalysis() { forceRefresh_.store(true); }
    CaptureStatus status() const;
    /// Any thread, wait-free: moves whenever the capture or the core changed (editor polling).
    uint64_t generation() const noexcept { return generation_.load() + core_->uiGeneration(); }
    std::array<uint8_t, 16> sessionKey() const;
    std::filesystem::path captureDir() const;

    /// Tests: waits until the FIFO is drained, no refresh is due, and the core has read + analysed
    /// everything captured (every captured span is playable). False on timeout.
    bool waitUntilSettled(std::chrono::milliseconds timeout);
    /// Tests: waits until every block handed to process() so far has been compared / written.
    bool waitUntilCaptured(std::chrono::milliseconds timeout);
    /// Tests: the spans the audio thread currently plays processed audio for.
    IntervalSet playableSpans() const;
    /// Tests: parks the capture worker while it holds the engine lock (true returns once it does).
    void pauseWorkerForTest(bool paused);
    /// Tests: engine-lock attempts made from inside process().
    long rtLockAttempts() const noexcept { return mu_.rtLockAttempts(); }

private:
    struct PlaybackMap
    {
        std::shared_ptr<const AudioBuffer> audio;   ///< the core buffer `valid` refers to (null: none)
        std::vector<IntervalSet::Interval> valid;   ///< playable (processed) spans of `audio`
        std::vector<IntervalSet::Interval> pending; ///< handed to the core, not yet playable (offline waits)
    };
    struct ReadSnapshot
    {
        const float* key = nullptr; ///< channel 0 of the core's read buffer
        IntervalSet coverage;       ///< captured when the read began
        IntervalSet invalidated;    ///< changed after that
    };
    class Reader;
    friend class Reader;

    // worker
    void workerLoop();
    void handleSlot(int64_t pos, int n, int ch, double rate, bool gap, bool stop, const float* const* data);
    void commit(int64_t pos, int n, const float* const* data, int ch, double rate);
    void maybeRefresh();
    void syncMapFromCore();
    // any non-audio thread, mu_ held
    void publishMapLocked();
    std::vector<uint8_t> manifestLocked() const;
    // core analysis worker
    bool readForCore(int64_t start, int64_t n, float* const* out, int channels);
    // audio thread
    void renderOutput(float* const* io, int ch, int n, int64_t pos, bool realtime) noexcept;
    void offlineWaitFor(int64_t a, int64_t b) noexcept;

    Config cfg_;
    std::unique_ptr<ControllerCore> core_;
    std::shared_ptr<ModHandle> handle_;
    std::shared_ptr<Reader> reader_;

    // ---- audio thread state (written in prepare(), read in process()) ----
    std::unique_ptr<CaptureFifo> fifo_;
    std::atomic<double> hostRate_{0.0};
    int maxBlock_ = 0;
    int channels_ = 0;
    bool wasPlaying_ = false;
    bool gapPending_ = true;
    std::vector<std::vector<float>> scratch_;
    std::array<float*, kMaxChannels> scratchPtrs_{};
    std::atomic<double> storeRate_{0.0}; ///< 0 until the first capture / a restore
    std::atomic<uint64_t> dropped_{0};
    RtSlot<PlaybackMap> map_;

    // ---- engine state (worker / message / core reader threads), guarded by mu_ ----
    mutable CheckedMutex mu_;
    std::mutex fifoMu_; ///< held by the worker while it drains; prepare() / setState() take it to swap / flush
    CaptureStore store_;
    std::array<uint8_t, 16> key_{};
    std::filesystem::path dir_;
    IntervalSet coverage_; ///< frames holding captured audio
    IntervalSet missing_;  ///< restored refs whose audio is gone (not yet re-captured)
    IntervalSet changed_;  ///< changed spans not yet re-analysed
    IntervalSet valid_;    ///< playable spans of mapAudio_
    IntervalSet pending_;  ///< handed to the core, not yet playable
    std::shared_ptr<const AudioBuffer> mapAudio_;
    std::vector<ReadSnapshot> snapshots_;
    bool accessGiven_ = false;
    bool storeFailed_ = false, forked_ = false;
    int storeChannels_ = 0;
    double storeRateLocked_ = 0.0;
    int64_t newFrames_ = 0; ///< captured since the last refresh request
    bool refreshDue_ = false;
    bool manifestDirty_ = false;
    uint64_t changes_ = 0;
    std::chrono::steady_clock::time_point lastCommit_{};
    std::vector<std::vector<float>> cmpScratch_;

    // ---- worker-only state (setState() touches it with fifoMu_ held) ----
    struct Run
    {
        bool active = false, confirmed = false;
        int64_t start = 0, end = 0;
        int ch = 0;
        double rate = 0.0;
        std::vector<std::vector<float>> held;
    } run_;

    std::atomic<bool> coreChanged_{true};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> forceRefresh_{false};
    std::atomic<bool> pauseReq_{false}, pauseAck_{false};
    std::atomic<uint64_t> generation_{1};
    std::thread worker_;
};
} // namespace hvda::plugin
