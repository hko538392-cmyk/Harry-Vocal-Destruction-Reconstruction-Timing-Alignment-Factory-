// spike_cli_outputs: drives the library function the hvda_spike CLI wraps (runSpike) on synthetic input.
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "Signals.h"
#include "SpikeCli.h"
#include "SpikeMetrics.h"

#include <hvda/io/Wav.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace sig = hvda::signals;
using hvda::AudioBuffer;

namespace
{
constexpr double kSr = 48000.0;
constexpr std::array<double, 3> kVowel = {700.0, 1200.0, 2600.0};

struct TempDir
{
    fs::path path;
    explicit TempDir(const std::string& tag)
    {
        path = fs::temp_directory_path() / ("hvda_spike_test_" + tag);
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
    std::string str(const std::string& n) const { return (path / n).string(); }
};

std::string slurp(const fs::path& p)
{
    std::ifstream f(p);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

int run(const std::vector<std::string>& args, std::string* err = nullptr)
{
    std::ostringstream out, e;
    const int rc = hvda::spike::runSpike(args, out, e);
    if (err) *err = e.str();
    return rc;
}

/// vowel, fricative-like noise, vowel; mono 48 kHz.
AudioBuffer phrase()
{
    return sig::concat({sig::silence(0.2, kSr), sig::vowel(223.0, kVowel, 0.5, kSr),
                        sig::noiseBurst(0.15, kSr, 0.25, 3u, 4000.0), sig::vowel(247.0, kVowel, 0.5, kSr),
                        sig::silence(0.2, kSr)});
}
} // namespace

TEST_CASE("spike_cli_outputs: pitch shift writes every file, equal lengths, sibilant metric", "[spike]")
{
    TempDir t("shift");
    hvda::writeWav(t.str("in.wav"), phrase(), 24);
    std::string err;
    const int rc = run({"pitch", "--in", t.str("in.wav"), "--mode", "shift", "--semitones", "3", "--out-dir", t.str("o"),
                        "--lossless", "yes"}, &err);
    INFO(err);
    REQUIRE(rc == 0);
    for (const char* f : {"A_hvda.wav", "B_signalsmith.wav", "C_original.wav", "segments.csv", "pitch.csv", "metrics.json"})
        CHECK(fs::exists(t.path / "o" / f));
    const auto a = hvda::readWav(t.str("o/A_hvda.wav"));
    const auto b = hvda::readWav(t.str("o/B_signalsmith.wav"));
    const auto c = hvda::readWav(t.str("o/C_original.wav"));
    CHECK(a.frames() == c.frames());
    CHECK(b.frames() == c.frames());
    const std::string m = slurp(t.path / "o" / "metrics.json");
    CHECK(m.find("\"sibilant_lsd_db\"") != std::string::npos);
    CHECK(m.find("\"source_lossless\": \"yes\"") != std::string::npos);
}

TEST_CASE("spike_cli_outputs: correct mode moves a flat note toward the semitone and keeps lengths", "[spike]")
{
    TempDir t("correct");
    hvda::writeWav(t.str("in.wav"), phrase(), 24);
    REQUIRE(run({"pitch", "--in", t.str("in.wav"), "--mode", "correct", "--strength", "1.0", "--out-dir", t.str("o")}) == 0);
    const auto a = hvda::readWav(t.str("o/A_hvda.wav"));
    const auto c = hvda::readWav(t.str("o/C_original.wav"));
    CHECK(a.frames() == c.frames());
    CHECK(fs::exists(t.path / "o" / "notes.csv"));
    // Unvoiced material is untouched, so the sibilant distance is tiny.
    const std::string m = slurp(t.path / "o" / "metrics.json");
    const auto at = m.find("\"sibilant_lsd_db\": ");
    REQUIRE(at != std::string::npos);
    CHECK(std::stod(m.substr(at + 19)) < 1.0);
}

namespace
{
/// notes.csv rows: start_s, end_s, centre_cents_re_a4, shift_cents.
std::vector<std::array<double, 4>> readNotes(const fs::path& p)
{
    std::vector<std::array<double, 4>> r;
    std::istringstream in(slurp(p));
    std::string line;
    std::getline(in, line); // header
    while (std::getline(in, line))
    {
        std::array<double, 4> v{};
        if (std::sscanf(line.c_str(), "%lf,%lf,%lf,%lf", &v[0], &v[1], &v[2], &v[3]) == 4) r.push_back(v);
    }
    return r;
}
} // namespace

TEST_CASE("spike_cli_outputs: correct mode pulls a short note less than a long one (humanized)", "[spike]")
{
    // A 0.5 s note 23 c flat of its semitone, then (after silence) a 0.1 s note 23 c sharp: the long
    // note is corrected fully, the short one by the short-note curve (about half at 100 ms). Before task
    // 6.9 every note got its full correction.
    TempDir t("correct_short");
    hvda::writeWav(t.str("in.wav"), sig::concat({sig::silence(0.2, kSr), sig::vowel(223.0, kVowel, 0.5, kSr), sig::silence(0.3, kSr),
                                                 sig::vowel(230.0, kVowel, 0.1, kSr), sig::silence(0.3, kSr)}), 24);
    REQUIRE(run({"pitch", "--in", t.str("in.wav"), "--mode", "correct", "--strength", "1.0", "--out-dir", t.str("o")}) == 0);
    const auto notes = readNotes(t.path / "o" / "notes.csv");
    REQUIRE(notes.size() == 2);
    const auto full = [](double c) { return std::round(c / 100.0) * 100.0 - c; };
    INFO("long " << notes[0][1] - notes[0][0] << " s shift " << notes[0][3] << "; short " << notes[1][1] - notes[1][0] << " s shift " << notes[1][3]);
    CHECK(notes[0][3] == Catch::Approx(full(notes[0][2])).margin(0.05));
    CHECK(std::fabs(full(notes[1][2])) > 15.0);
    CHECK(std::fabs(notes[1][3]) < 0.75 * std::fabs(full(notes[1][2])));
    CHECK(notes[1][3] * full(notes[1][2]) >= 0.0); // same direction, never past the semitone
}

TEST_CASE("spike_cli_outputs: --short-note-min/--short-note-full change the per-note shift", "[spike]")
{
    TempDir t("correct_short_flags");
    hvda::writeWav(t.str("in.wav"), sig::concat({sig::silence(0.2, kSr), sig::vowel(223.0, kVowel, 0.5, kSr), sig::silence(0.3, kSr),
                                                 sig::vowel(230.0, kVowel, 0.1, kSr), sig::silence(0.3, kSr)}), 24);
    // Curve moved below the 0.1 s note: it is now corrected fully.
    REQUIRE(run({"pitch", "--in", t.str("in.wav"), "--mode", "correct", "--strength", "1.0", "--short-note-min", "0.01",
                 "--short-note-full", "0.02", "--out-dir", t.str("o")}) == 0);
    const auto notes = readNotes(t.path / "o" / "notes.csv");
    REQUIRE(notes.size() == 2);
    CHECK(notes[1][3] == Catch::Approx(std::round(notes[1][2] / 100.0) * 100.0 - notes[1][2]).margin(0.05));
    std::string err;
    CHECK(run({"pitch", "--in", t.str("in.wav"), "--mode", "correct", "--strength", "1.0", "--short-note-min", "0.2",
               "--short-note-full", "0.1", "--out-dir", t.str("o2")}, &err) == 2);
}

namespace
{
double normCorr(const AudioBuffer& x, const AudioBuffer& y)
{
    double xy = 0, xx = 0, yy = 0;
    const size_t n = std::min(x.frames(), y.frames());
    for (size_t i = 0; i < n; ++i)
    {
        xy += double(x.data[0][i]) * y.data[0][i];
        xx += double(x.data[0][i]) * x.data[0][i];
        yy += double(y.data[0][i]) * y.data[0][i];
    }
    return xy / std::sqrt(xx * yy);
}

/// Runs a blind shift at `seed`, checks seed text, loudness and that key.json maps X1/X2 to the right
/// content (up to the matching gain), and returns true when X1 is A_hvda.
bool blindRun(const TempDir& t, const std::string& tag, unsigned long long seed)
{
    const std::string od = t.str(tag);
    REQUIRE(run({"pitch", "--in", t.str("in.wav"), "--mode", "shift", "--semitones", "-3", "--out-dir", od, "--blind",
                 "--seed", std::to_string(seed)}) == 0);
    const std::string key = slurp(t.path / tag / "key.json");
    CHECK(key.find("\"seed\": " + std::to_string(seed) + ",") != std::string::npos);
    const auto x1 = hvda::readWav(od + "/X1.wav"), x2 = hvda::readWav(od + "/X2.wav");
    const auto a = hvda::readWav(od + "/A_hvda.wav"), b = hvda::readWav(od + "/B_signalsmith.wav");
    CHECK(std::abs(hvda::spike::integratedLoudnessLufs(x1) - hvda::spike::integratedLoudnessLufs(x2)) <= 0.5);
    const bool x1IsA = key.find("\"X1\": \"A_hvda\"") != std::string::npos;
    const bool x1IsB = key.find("\"X1\": \"B_signalsmith\"") != std::string::npos;
    REQUIRE((x1IsA != x1IsB));
    CHECK(key.find(x1IsA ? "\"X2\": \"B_signalsmith\"" : "\"X2\": \"A_hvda\"") != std::string::npos);
    // The two renders must differ, so correlation distinguishes them.
    REQUIRE(normCorr(a, b) < 0.99);
    CHECK(normCorr(x1, x1IsA ? a : b) > 0.9999);
    CHECK(normCorr(x2, x1IsA ? b : a) > 0.9999);
    return x1IsA;
}
} // namespace

TEST_CASE("spike_cli_outputs: blind pair is loudness matched, seeded, keyed and the key is true", "[spike]")
{
    TempDir t("blind");
    hvda::writeWav(t.str("in.wav"), phrase(), 24);
    // 9-digit seeds must be recorded exactly (no exponent form); scan seeds until both orders are seen.
    bool sawA = false, sawB = false;
    for (unsigned long long seed = 123456789ull; seed < 123456789ull + 12 && !(sawA && sawB); ++seed)
        (blindRun(t, "s" + std::to_string(seed), seed) ? sawA : sawB) = true;
    CHECK(sawA);
    CHECK(sawB);
    // Same seed, same key.
    blindRun(t, "again", 123456789ull);
    CHECK(slurp(t.path / "again" / "key.json") == slurp(t.path / "s123456789" / "key.json"));
}

TEST_CASE("spike_cli_outputs: align writes aligned.wav and timemap.csv", "[spike]")
{
    TempDir t("align");
    const AudioBuffer guide = phrase();
    // The dub is the same phrase 60 ms late.
    const AudioBuffer dub = sig::concat({sig::silence(0.06, kSr), phrase()});
    hvda::writeWav(t.str("g.wav"), guide, 24);
    hvda::writeWav(t.str("d.wav"), dub, 24);
    std::string err;
    REQUIRE(run({"align", "--guide", t.str("g.wav"), "--dub", t.str("d.wav"), "--tolerance-ms", "25", "--out-dir",
                 t.str("o")}, &err) == 0);
    INFO(err);
    CHECK(fs::exists(t.path / "o" / "aligned.wav"));
    CHECK(fs::exists(t.path / "o" / "timemap.csv"));
    CHECK(fs::exists(t.path / "o" / "metrics.json"));
    CHECK(hvda::readWav(t.str("o/aligned.wav")).frames() > 0);
}

TEST_CASE("spike_cli_outputs: trackerr reports octave and voicing errors against a known reference", "[spike]")
{
    TempDir t("trackerr");
    // 0.2 s silence, 2.0 s of 220 Hz, 0.2 s silence.
    const AudioBuffer b = sig::concat({sig::silence(0.2, kSr), sig::vowel(220.0, kVowel, 2.0, kSr), sig::silence(0.2, kSr)});
    hvda::writeWav(t.str("in.wav"), b, 24);
    {
        std::ofstream r(t.str("ref.csv"));
        r << "time_s,f0_hz\n";
        for (int i = 0; i < 200; ++i)
        {
            const double ts = 0.2 + i * 0.01; // 10 ms grid inside the voiced region [0.2, 2.2)
            double hz = 220.0;
            if (ts >= 0.6 && ts < 1.0) hz = 110.0;      // 40 frames: reference an octave below the truth
            if (ts >= 1.4 && ts < 1.8) hz = 0.0;        // 40 frames: reference says unvoiced, tracker voiced
            r << ts << "," << hz << "\n";
        }
    }
    std::ostringstream out, e;
    REQUIRE(hvda::spike::runSpike({"trackerr", "--in", t.str("in.wav"), "--ref", t.str("ref.csv")}, out, e) == 0);
    const std::string m = out.str();
    auto num = [&](const std::string& key) {
        const auto at = m.find("\"" + key + "\": ");
        REQUIRE(at != std::string::npos);
        return std::stod(m.substr(at + key.size() + 4));
    };
    CHECK(num("ref_frames") == 200.0);
    // 40/200 voicing mismatches and 40/160 octave errors (a few edge frames either way).
    CHECK(num("voicing_error_rate") == Catch::Approx(40.0 / 200.0).margin(0.03));
    CHECK(num("octave_error_rate") == Catch::Approx(40.0 / 160.0).margin(0.04));
    CHECK(num("gross_error_rate") < 0.05);
}
