#pragma once

#include "WorkspaceBackend.h"

#include <hvda/model/SampleRange.h>

#include <juce_graphics/juce_graphics.h>

#include <functional>

namespace hvda::ui
{
/// Min / max envelope of a mono signal at several resolutions (each level 4x coarser). Immutable once
/// built, so painting and the build thread never contend.
class PeakPyramid
{
public:
    static constexpr int kBaseBlock = 16;
    /// `read(start, n, dst)` fills n mono samples; false aborts the build (returns null).
    using Reader = std::function<bool(int64_t start, int n, float* dst)>;
    static std::shared_ptr<const PeakPyramid> build(int64_t frames, const Reader& read, const std::function<bool()>& cancelled = {});

    int64_t frames() const { return frames_; }
    /// Envelope of source samples [s0, s1) at roughly one block per `samplesPerPixel`. Returns false if
    /// the range is empty. Cost is O(blocks in the range at the chosen level).
    bool minmax(int64_t s0, int64_t s1, float& mn, float& mx, double samplesPerBin) const;
    /// Level used for a given bin size (exposed for tests).
    int levelFor(double samplesPerBin) const;

private:
    struct Level
    {
        int64_t block = kBaseBlock;
        std::vector<float> mn, mx;
    };
    int64_t frames_ = 0;
    std::vector<Level> levels_;
};

/// A note as the piano roll draws it.
struct NoteView
{
    SampleRange range; ///< source samples
    float centreCents = 0.0f;
    float rms = 0.0f; ///< linear RMS of the mono mix over the note
};

struct CurvePoint
{
    int64_t pos = 0; ///< source sample
    float cents = 0.0f;
};

/// Everything the lanes and the piano roll draw for one analysed track. Built once per analysis on a
/// worker thread (never on the message thread) and shared immutably.
struct TrackView
{
    std::shared_ptr<const PeakPyramid> original;
    std::vector<NoteView> notes; ///< ascending, non-overlapping (CrudeNotes tile their runs)
    std::vector<CurvePoint> curve; ///< voiced frames only, ascending
    int hop = 1;
    float refRms = 1.0f; ///< the loudest note's RMS: blob height is rms / refRms of a semitone-ish unit
    float minCents = 0.0f, maxCents = 0.0f;
};

std::shared_ptr<const TrackView> buildTrackView(const plugin::AnalysedSource& a, const std::function<bool()>& cancelled = {});

/// Cents of a frequency relative to A4 = 440 Hz.
float hzToCents(float hz);

/// The workspace's per-track state: the latest snapshot plus what was derived from it.
struct TrackModel
{
    TrackSnapshot snap;
    juce::Colour colour;
    bool expanded = false;
    std::shared_ptr<const TrackView> view;             ///< for snap.analysis (null while building / unanalysed)
    std::shared_ptr<const PeakPyramid> output;         ///< processed audio envelope (null until built)
    const void* viewFor = nullptr;                      ///< snap.analysis the view was (or is being) built for
    uint64_t outputFor = ~uint64_t{0};                             ///< edit revision the output was (or is being) built for
    bool outputBuilding = false, outputStale = false;
    bool outputFailed = false;                          ///< the last output read failed ...
    uint64_t outputFailedGen = 0;                       ///< ... at this backend generation (retry only after it changes)

    int64_t timelineStart() const { return snap.timelineOffset; }
    int64_t timelineEnd() const { return snap.timelineOffset + snap.length; }
    /// Edit currently applied to a note (anchor == range), or nullptr.
    const NoteEdit* editFor(const SampleRange& r) const
    {
        for (const auto& e : snap.noteEdits)
            if (e.anchor == r)
                return &e;
        return nullptr;
    }
    float editedCentsOffset(const SampleRange& r) const
    {
        const NoteEdit* e = editFor(r);
        return e != nullptr ? e->pitchCents : 0.0f;
    }
};
} // namespace hvda::ui
