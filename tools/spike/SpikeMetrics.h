#pragma once

#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/io/Wav.h>

#include <cstddef>
#include <string>
#include <vector>

namespace hvda::spike
{
/// Integrated loudness in LUFS: ITU-R BS.1770-4 K-weighting (pre-filter high shelf + RLB high-pass,
/// coefficients derived for the file's rate), 400 ms blocks at 75% overlap, absolute gate -70 LUFS and
/// relative gate -10 LU. Channels are summed with weight 1 (mono, stereo; no surround weights). Returns
/// -infinity when no block passes the gates. Approximation caveat: no true-peak, no resampling of
/// non-48 kHz material, signals under 400 ms are measured as one block.
double integratedLoudnessLufs(const AudioBuffer& b);

struct SibilantResult
{
    double lsdDb = 0.0; ///< mean over frames of the RMS over bins of the dB difference
    int frames = 0;     ///< frames measured (0: no Unvoiced material long enough; lsdDb is then 0)
};
/// 4-12 kHz log-spectral distance between `a` (output) and `b` (original), mono and equal length,
/// over every Unvoiced segment: 1024-sample Hann frames, hop 512, frames fully inside a segment;
/// the band is clipped to 0.95 x Nyquist.
SibilantResult sibilantLsd(const std::vector<float>& a, const std::vector<float>& b, double sr,
                           const std::vector<Segment>& segments);

struct RefFrame
{
    double t = 0.0;  ///< seconds
    double hz = 0.0; ///< 0 = unvoiced
};
/// Reads `time_s,f0_hz` rows (a non-numeric first row is a header). Throws std::runtime_error.
std::vector<RefFrame> readRefCsv(const std::string& path);

struct TrackerErrors
{
    size_t refFrames = 0;       ///< reference frames inside the track
    size_t skipped = 0;         ///< reference frames outside the track
    size_t refVoiced = 0;
    size_t bothVoiced = 0;
    size_t octaveErrors = 0;    ///< both voiced, tracker an octave (or more) off: |err - 1200 k| <= 50 c, k != 0
    size_t octaveUp = 0;        ///< of those, tracker above the reference
    size_t grossErrors = 0;     ///< both voiced, not an octave error, |err| > 50 c
    size_t voicingMisses = 0;   ///< reference voiced, tracker unvoiced
    size_t voicingFalseAlarms = 0; ///< reference unvoiced, tracker voiced
    double medianAbsCents = 0.0; ///< over both-voiced frames within 50 c of the reference
};
/// Compares the tracker to a reference (each reference frame against the nearest track frame).
TrackerErrors compareTracker(const PitchTrack& track, const std::vector<RefFrame>& ref);
} // namespace hvda::spike
