#pragma once

#include <hvda/analysis/Segments.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Lead-vocal election: what each instance measures about its capture, how that is scored, and the
// deterministic rule every instance applies to the same published records (design doc, section 2).
// Framework-free, pure; never used on the audio thread.

namespace hvda
{
/// Measured over the captured spans of one take. All fields are plain numbers so they travel in the peer
/// heartbeat.
struct VocalStats
{
    double coverage = 0.0;   ///< voiced time / captured time, 0..1
    double steadiness = 0.0; ///< 1 = even level across the voiced material, 0 = wildly uneven
    double levelDb = -120.0; ///< RMS of the voiced audio, dBFS
    double dryness = 0.0;    ///< 1 = silent between phrases (no room / tail / noise), 0 = as loud as the voice
    double seconds = 0.0;    ///< captured length
    double clipped = 0.0;    ///< fraction of voiced samples at or above 0.999 full scale
};

/// `mono` is the take's mono mix over capture samples [0, n); `spans` the captured sample ranges (the rest
/// is a hole, ignored); `segments` the classification of the whole buffer (Segments.h).
VocalStats computeVocalStats(const float* mono, size_t n, double sr, const std::vector<std::pair<int64_t, int64_t>>& spans,
                             const std::vector<Segment>& segments);

/// 0..1: 0.35 coverage + 0.15 steadiness + 0.15 level + 0.15 dryness + 0.20 length.
double scoreStats(const VocalStats& s);
/// A take that can be lead at all: at least 2 s captured and voiced for more than 5 % of it.
bool isLeadCandidate(const VocalStats& s);

/// The user's last say about who leads, as published by the instance they set it on.
struct LeadChoice
{
    bool manual = false; ///< true: `key` leads; false: back to automatic
    std::string key;     ///< trackKey of the chosen lead (manual only)
    double at = 0.0;     ///< wall-clock seconds when chosen; 0 = never chosen
};

/// One live instance as seen by the election.
struct LeadInput
{
    std::string key;           ///< trackKey (session key, hex): stable across reloads
    bool hasCapture = false;   ///< published a capture
    bool hasStats = false;
    VocalStats stats;
    std::string believedLead;  ///< the lead this instance currently believes in ("" = none yet)
    LeadChoice choice;
};

struct LeadDecision
{
    enum class Why
    {
        None,      ///< nobody can lead yet (no captures, or none long / voiced enough)
        Only,      ///< a single instance: it leads itself
        Score,     ///< highest score
        Incumbent, ///< kept: the challenger's lead over it is within the margin
        Manual     ///< the user chose it
    };
    std::string key; ///< "" when Why::None
    Why why = Why::None;
    double score = 0.0;
};

/// Pure function of `peers` (order independent): the same on every instance that reads the same records.
/// `margin`: how much a challenger must beat the incumbent (the most common believedLead among the
/// peers, ties to the smaller key) by.
LeadDecision electLead(const std::vector<LeadInput>& peers, double margin = 0.08);
} // namespace hvda
