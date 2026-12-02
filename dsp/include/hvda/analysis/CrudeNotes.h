#pragma once

#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>

#include <cstdint>
#include <vector>

namespace hvda
{
/// Half-open sample range [start, end).
struct SampleRange
{
    int64_t start = 0;
    int64_t end = 0;
};

/// A rough note: a stretch of voiced pitch around one stable centre. Not the note model (M3); just
/// enough for the M0 spike's `correct` mode.
struct CrudeNote
{
    SampleRange range;
    float centreCents = 0.0f; ///< robust centre pitch in cents relative to A4 = 440 Hz (0 = 440 Hz)
};

/// Crude notes from a pitch track and its segments.
///
/// - A note never spans anything but Voiced/Creak material: every maximal run of adjacent
///   Voiced/Creak segments is a candidate, so Silence, Breath and Unvoiced gaps always split notes.
/// - Inside a run the voiced track frames (cents re A4) are median-filtered over 200 ms, which keeps
///   steps and removes vibrato. A new note starts where that trajectory leaves the median of the
///   current note's last 300 ms by more than 80 cents for 4 consecutive frames (and the current note
///   has at least 8 frames). Vibrato of +/-50 cents and slow drift therefore do not split a note.
/// - The centre is the median of the raw voiced frames of the note.
/// - A run (or tail) with fewer than 3 voiced frames yields no note; a short tail joins the note before.
/// - Notes in a run tile the run: the first starts at the run start, each next starts midway between
///   the last frame of the previous note and its own first frame, the last ends at the run end.
std::vector<CrudeNote> crudeNotes(const PitchTrack& track, const std::vector<Segment>& segments);
} // namespace hvda
