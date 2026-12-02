#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "Signals.h"

#include <hvda/analysis/CrudeNotes.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>

#include <array>
#include <cmath>
#include <vector>

namespace sig = hvda::signals;
using hvda::AudioBuffer;

namespace
{
constexpr double kSr = 48000.0;
constexpr std::array<double, 3> kVowel = {700.0, 1200.0, 2600.0};

std::vector<hvda::CrudeNote> notesOf(const AudioBuffer& b)
{
    const auto track = hvda::trackPitch(b.data[0].data(), b.frames(), b.sampleRate);
    const auto segs = hvda::classifySegments(b.data[0].data(), b.frames(), b.sampleRate, track);
    return hvda::crudeNotes(track, segs);
}

double centsA4(double hz) { return 1200.0 * std::log2(hz / 440.0); }
} // namespace

TEST_CASE("crude_notes: a glide-free two-note sequence gives 2 notes with the right centres", "[analysis][notes]")
{
    // 220 Hz then 261.63 Hz (a minor third up), joined directly (no gap).
    const AudioBuffer b = sig::concat({sig::silence(0.2, kSr), sig::vowel(220.0, kVowel, 0.6, kSr),
                                       sig::vowel(261.63, kVowel, 0.6, kSr), sig::silence(0.2, kSr)});
    const auto notes = notesOf(b);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].centreCents == Catch::Approx(centsA4(220.0)).margin(20.0));
    CHECK(notes[1].centreCents == Catch::Approx(centsA4(261.63)).margin(20.0));
    CHECK(notes[0].range.start < notes[0].range.end);
    CHECK(notes[0].range.end <= notes[1].range.start);
    // The split sits near the true join at 0.8 s.
    CHECK(std::abs(static_cast<double>(notes[1].range.start) / kSr - 0.8) < 0.06);
}

TEST_CASE("crude_notes: vibrato of +/-50 cents does not split a note", "[analysis][notes]")
{
    const AudioBuffer b = sig::concat({sig::silence(0.2, kSr), sig::vibrato(220.0, 50.0, 5.5, 1.5, kSr),
                                       sig::silence(0.2, kSr)});
    const auto notes = notesOf(b);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].centreCents == Catch::Approx(centsA4(220.0)).margin(25.0));
}

TEST_CASE("crude_notes: an unvoiced gap splits notes", "[analysis][notes]")
{
    // Same pitch either side of a noise burst: still two notes.
    const AudioBuffer b = sig::concat({sig::silence(0.2, kSr), sig::vowel(220.0, kVowel, 0.5, kSr),
                                       sig::noiseBurst(0.12, kSr, 0.3, 7u, 4000.0), sig::vowel(220.0, kVowel, 0.5, kSr),
                                       sig::silence(0.2, kSr)});
    const auto notes = notesOf(b);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].range.end <= notes[1].range.start);
    CHECK(notes[0].centreCents == Catch::Approx(notes[1].centreCents).margin(20.0));
}

TEST_CASE("crude_notes: no voiced material gives no notes", "[analysis][notes]")
{
    CHECK(notesOf(sig::silence(0.5, kSr)).empty());
}
