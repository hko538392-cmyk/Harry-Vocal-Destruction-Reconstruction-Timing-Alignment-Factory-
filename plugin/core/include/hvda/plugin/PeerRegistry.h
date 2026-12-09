#pragma once

#include <hvda/align/Lead.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// Peer discovery PROBE for HVDA Editor for Logic: can instances of the plug-in find each other in real
// Logic Pro (which hosts AUs out of process and sandboxed)? Diagnostic only: no alignment, no lead
// detection. Framework-free (POSIX), so tests/plugin runs it in every config.
//
// Two discovery paths, both MESSAGE THREAD ONLY (the audio thread never touches this class):
//   in process     a static, mutex-guarded list of live registries (instances sharing one host process);
//   cross process  every registry writes a heartbeat JSON (atomically: temp file, then rename) to
//                  <peersDir>/<instanceId>.json about once a second and deletes it on destruction. A file
//                  counts as a peer only while its heartbeat is younger than staleSeconds; malformed and
//                  stale files are ignored.
// For every peer that has a capture, its capture.wav is opened read-only (no lock taken) and its length
// read from the WAV header: the proof that one instance can read another's capture.

namespace hvda::plugin
{
/// What one instance publishes about itself (the heartbeat file's content).
struct PeerRecord
{
    std::string instanceId; ///< [A-Za-z0-9_-]{1,64}
    int64_t pid = 0;
    std::string trackName;      ///< empty: the host never told us
    uint32_t trackColour = 0;   ///< ARGB; 0: unknown
    double sampleRate = 0.0;
    std::vector<std::pair<int64_t, int64_t>> ranges; ///< captured timeline sample ranges [start, end)
    std::string capturePath;    ///< <captureDir>/capture.wav; empty: nothing captured
    double heartbeat = 0.0;     ///< unix seconds when written
    // ---- vocal sync (schema 2; every field optional, absent in a heartbeat from an older build) ----
    int schema = 2;             ///< 2 when written by this build; a reader ignores the fields below of a schema it does not know
    std::string trackKey;       ///< session key (hex): the stable identity of the take, unlike instanceId
    int64_t origin = 0;         ///< timeline sample of capture sample 0 (capture.wav frame f = timeline f + origin)
    bool hasStats = false;
    VocalStats stats;           ///< measured over this instance's capture
    std::string believedLead;   ///< trackKey this instance currently believes is lead ("" = none)
    LeadChoice choice;          ///< the user's last Make lead / Auto on this instance
    std::string alignState;     ///< informational: idle | waiting | running | aligned | failed
    std::string alignDetail;    ///< readable reason / lead name
};

/// The part of a PeerRecord the vocal-sync layer owns (set through PeerRegistry::setSync).
struct SyncPublish
{
    std::string trackKey;
    int64_t origin = 0;
    bool hasStats = false;
    VocalStats stats;
    std::string believedLead;
    LeadChoice choice;
    std::string alignState, alignDetail;
};

/// Result of reading a capture.wav header read-only.
struct CaptureLength
{
    bool ok = false;
    std::string error; ///< why not (strerror text or a format problem)
    int64_t frames = 0;
    double sampleRate = 0.0;
    int channels = 0;
    double seconds() const { return sampleRate > 0.0 ? static_cast<double>(frames) / sampleRate : 0.0; }
};

/// One instance as seen from this one.
struct PeerEntry
{
    PeerRecord rec;
    bool isSelf = false;
    bool sameProcess = false; ///< rec.pid == this process
    bool viaFile = false;     ///< discovered through its heartbeat file (else through the in-process list)
    bool hasCapture = false;  ///< published a capture path
    CaptureLength length;     ///< read of its capture.wav (meaningful when hasCapture)
};

struct PeerSnapshot
{
    bool valid = false; ///< a scan has completed
    // What went wrong (a sandbox denial must not look like "no peers"):
    std::string heartbeatError; ///< the last heartbeat write failure ("rename: Operation not permitted"); empty: ok
    std::string logError;       ///< the last peers.log open / write failure (the line went to stderr instead)
    int skippedStale = 0;       ///< heartbeat files ignored as stale
    int skippedBad = 0;         ///< ... as unreadable / malformed
    int skippedFuture = 0;      ///< ... as dated in the future
    double oldestStaleSeconds = 0.0; ///< age of the oldest stale one
    std::vector<PeerEntry> entries; ///< self first, then the others sorted by track name / id
    int total() const { return static_cast<int>(entries.size()); }
    int sameProcess() const;
    int otherProcess() const;
    /// "Peers: 2 (same process 2, other process 0): Lead Vox [45.2 s], Dbl L [44.9 s]"
    std::string summary() const;
};

class PeerRegistry
{
public:
    struct Config
    {
        std::filesystem::path peersDir;  ///< <home>/Music/HVDA/Peers
        std::filesystem::path logFile;   ///< <home>/Music/HVDA/Logs/peers.log; empty: no log
        double heartbeatSeconds = 1.0;
        double staleSeconds = 3.0;
        double cleanupSeconds = 60.0;    ///< heartbeat files older than this (dead instances) are deleted
        std::function<double()> now;     ///< unix seconds; default: the system clock
        std::function<int64_t()> pid;    ///< default: getpid()
    };

    static std::filesystem::path defaultPeersDir();  ///< <real home>/Music/HVDA/Peers
    static std::filesystem::path defaultLogFile();   ///< <real home>/Music/HVDA/Logs/peers.log

    explicit PeerRegistry(Config cfg);
    ~PeerRegistry(); ///< leaves the in-process list and deletes this instance's heartbeat file
    PeerRegistry(const PeerRegistry&) = delete;
    PeerRegistry& operator=(const PeerRegistry&) = delete;

    const std::string& instanceId() const noexcept { return id_; }

    // ---- non-audio threads ----
    void setIdentity(const std::string& trackName, uint32_t colourARGB); ///< writes a heartbeat at the next tick()
    /// Publishes the vocal-sync fields with the next heartbeat (written at the next tick() when they changed).
    void setSync(const SyncPublish& p);
    void setCapture(double sampleRate, std::vector<std::pair<int64_t, int64_t>> ranges, const std::string& capturePath);

    // ---- message thread ----
    /// True when tick() would write a heartbeat now (the caller refreshes setCapture() only then).
    bool due() const;
    /// Writes the heartbeat when due (or the identity changed), rescans the peers, logs a change.
    /// Returns true when the snapshot differs from the previous one.
    bool tick();
    /// Writes the heartbeat file now (atomic).
    bool writeHeartbeat();
    /// Rescans the in-process list and the peers directory now; updates the snapshot and the log.
    bool refresh();

    PeerSnapshot snapshot() const; ///< any thread
    std::string summary() const { return snapshot().summary(); }

    // ---- helpers (public for tests) ----
    static std::string encode(const PeerRecord& r);
    static bool decode(const std::string& text, PeerRecord& out); ///< false: malformed (never throws)
    static CaptureLength readCaptureLength(const std::filesystem::path& wav);

private:
    PeerRecord selfCopy() const;
    double now() const;
    void logIfChanged(PeerSnapshot& s);
    std::string logLine(const PeerSnapshot& s) const;

    Config cfg_;
    std::string id_;
    int64_t pid_ = 0;

    mutable std::mutex selfMu_;
    PeerRecord self_;
    bool identityDirty_ = true;

    // message-thread state
    double lastBeat_ = -1.0e18;
    std::string lastSignature_;
    bool wroteOnce_ = false;
    std::string heartbeatError_; ///< message thread
    std::string logError_;       ///< message thread

    mutable std::mutex snapMu_;
    PeerSnapshot snap_;

};
} // namespace hvda::plugin
