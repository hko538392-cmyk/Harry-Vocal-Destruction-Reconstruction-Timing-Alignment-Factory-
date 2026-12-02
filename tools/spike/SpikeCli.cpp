// hvda_spike: M0 gate CLI. Offline tool; allocation and I/O are fine here. No DSP lives in this file
// beyond glue (excerpting, mono mix, loudness-matched blind pairs); correct mode uses hvda::humanizedCorrection.
#include "SpikeCli.h"

#include "SpikeMetrics.h"

#include <hvda/align/DtwSpike.h>
#include <hvda/analysis/CrudeNotes.h>
#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/Formant.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Humanize.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <signalsmith-stretch/signalsmith-stretch.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <ostream>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace hvda::spike
{
namespace
{
struct UsageError : std::runtime_error { using std::runtime_error::runtime_error; };

const char* kUsage =
    "usage:\n"
    "  hvda_spike pitch --in x.wav --mode shift --semitones N | --mode correct --strength 0..1 --out-dir DIR\n"
    "                   [--short-note-min S (0.05)] [--short-note-full S (0.15)]   (correct: notes <= min not\n"
    "                   corrected, >= full fully, smoothstep between)\n"
    "                   [--blind [--seed N] [--against other.wav]] [--seconds S] [--lossless yes|no]\n"
    "  hvda_spike align --guide g.wav --dub d.wav [--tolerance-ms 25] --out-dir DIR\n"
    "                   [--blind --against other.wav [--seed N]]\n"
    "  hvda_spike trackerr --in x.wav --ref ref.csv [--out report.json]\n";

struct Args
{
    std::map<std::string, std::string> v;
    std::set<std::string> used;
    bool has(const std::string& k) { used.insert(k); return v.count(k) != 0; }
    std::string get(const std::string& k) { used.insert(k); auto it = v.find(k); return it == v.end() ? "" : it->second; }
    std::string need(const std::string& k)
    {
        if (!has(k)) throw UsageError("missing --" + k);
        return get(k);
    }
    double num(const std::string& k, double dflt)
    {
        if (!has(k)) return dflt;
        try { return std::stod(get(k)); } catch (...) { throw UsageError("--" + k + " needs a number"); }
    }
};

Args parseArgs(const std::vector<std::string>& a, size_t from)
{
    static const std::set<std::string> flags = {"blind"};
    Args r;
    for (size_t i = from; i < a.size(); ++i)
    {
        if (a[i].rfind("--", 0) != 0) throw UsageError("unexpected argument " + a[i]);
        std::string k = a[i].substr(2), val;
        const auto eq = k.find('=');
        if (eq != std::string::npos) { val = k.substr(eq + 1); k = k.substr(0, eq); }
        else if (flags.count(k)) val = "1";
        else if (i + 1 < a.size()) val = a[++i];
        else throw UsageError("--" + k + " needs a value");
        r.v[k] = val;
    }
    return r;
}

const char* className(SegmentClass c)
{
    switch (c)
    {
        case SegmentClass::Silence: return "Silence";
        case SegmentClass::Breath: return "Breath";
        case SegmentClass::Unvoiced: return "Unvoiced";
        case SegmentClass::Voiced: return "Voiced";
        case SegmentClass::Creak: return "Creak";
    }
    return "?";
}

// ---- small JSON writer ------------------------------------------------------------------------
std::string num(double v)
{
    if (!std::isfinite(v)) return "null";
    char b[48];
    std::snprintf(b, sizeof b, "%.6g", v);
    return b;
}
std::string str(const std::string& s)
{
    std::string o = "\"";
    for (char c : s) { if (c == '"' || c == '\\') o += '\\'; o += c; }
    return o + "\"";
}
struct Json
{
    std::vector<std::pair<std::string, std::string>> kv;
    Json& add(const std::string& k, const std::string& raw) { kv.emplace_back(k, raw); return *this; }
    Json& n(const std::string& k, double v) { return add(k, num(v)); }
    Json& s(const std::string& k, const std::string& v) { return add(k, str(v)); }
    Json& u(const std::string& k, unsigned long long v) { return add(k, std::to_string(v)); } // exact integers
    Json& b(const std::string& k, bool v) { return add(k, v ? "true" : "false"); }
    std::string dump() const
    {
        std::string o = "{\n";
        for (size_t i = 0; i < kv.size(); ++i)
            o += "  \"" + kv[i].first + "\": " + kv[i].second + (i + 1 < kv.size() ? ",\n" : "\n");
        return o + "}\n";
    }
};
void writeText(const fs::path& p, const std::string& s)
{
    std::ofstream f(p);
    if (!f) throw std::runtime_error("cannot write " + p.string());
    f << s;
}

// ---- audio helpers ----------------------------------------------------------------------------
/// Skips leading digital silence, then keeps at most `seconds` (0 = all).
AudioBuffer loadExcerpt(const std::string& path, double seconds)
{
    AudioBuffer full = readWav(path);
    const size_t total = full.frames();
    size_t first = 0;
    for (; first < total; ++first)
    {
        bool nz = false;
        for (const auto& ch : full.data) if (ch[first] != 0.f) { nz = true; break; }
        if (nz) break;
    }
    size_t len = total - first;
    if (seconds > 0) len = std::min(len, static_cast<size_t>(seconds * full.sampleRate));
    AudioBuffer out;
    out.sampleRate = full.sampleRate;
    out.channels = full.channels;
    out.data.resize(static_cast<size_t>(full.channels));
    for (int c = 0; c < full.channels; ++c)
        out.data[static_cast<size_t>(c)].assign(full.data[static_cast<size_t>(c)].begin() + static_cast<std::ptrdiff_t>(first),
                                                full.data[static_cast<size_t>(c)].begin() + static_cast<std::ptrdiff_t>(first + len));
    return out;
}

std::vector<float> monoMix(const AudioBuffer& b)
{
    std::vector<float> m(b.frames(), 0.f);
    for (size_t i = 0; i < m.size(); ++i)
    {
        double s = 0;
        for (int c = 0; c < b.channels; ++c) s += b.data[static_cast<size_t>(c)][i];
        m[i] = static_cast<float>(s / b.channels);
    }
    return m;
}

float peakOf(const AudioBuffer& b)
{
    float p = 0;
    for (const auto& ch : b.data) for (float v : ch) p = std::max(p, std::fabs(v));
    return p;
}

struct Analysis
{
    std::vector<float> mono;
    PitchTrack track;
    std::vector<Segment> segs;
    PitchMarks marks;
};
Analysis analyse(const AudioBuffer& in)
{
    Analysis a;
    a.mono = monoMix(in);
    a.track = trackPitch(a.mono.data(), a.mono.size(), in.sampleRate);
    a.segs = classifySegments(a.mono.data(), a.mono.size(), in.sampleRate, a.track);
    a.marks = findPitchMarks(a.mono.data(), a.mono.size(), in.sampleRate, a.track, a.segs);
    return a;
}

void writeSegmentsCsv(const fs::path& p, const std::vector<Segment>& segs, double sr)
{
    std::string s = "start_s,end_s,class,confidence\n";
    char b[128];
    for (const auto& g : segs)
    {
        std::snprintf(b, sizeof b, "%.5f,%.5f,%s,%.3f\n", g.start / sr, g.end / sr, className(g.cls), static_cast<double>(g.confidence));
        s += b;
    }
    writeText(p, s);
}
void writePitchCsv(const fs::path& p, const PitchTrack& t)
{
    std::string s = "time_s,f0_hz,confidence,voiced\n";
    char b[128];
    for (const auto& f : t.frames)
    {
        std::snprintf(b, sizeof b, "%.5f,%.3f,%.3f,%d\n", f.samplePos / t.sampleRate, static_cast<double>(f.hz),
                      static_cast<double>(f.confidence), f.voiced ? 1 : 0);
        s += b;
    }
    writeText(p, s);
}

/// Signalsmith reference with formant compensation on. The transposition follows `pm` in 256-sample
/// chunks (the value at the chunk's input-aligned centre), so a per-note map works as well as a constant.
AudioBuffer signalsmithRender(const AudioBuffer& in, const PitchMap& pm)
{
    signalsmith::stretch::SignalsmithStretch<float> st(12345);
    st.presetDefault(in.channels, static_cast<float>(in.sampleRate));
    st.setFormantFactor(1.0f, true);
    const int n = static_cast<int>(in.frames());
    const int lat = st.inputLatency() + st.outputLatency();
    const size_t total = static_cast<size_t>(n + lat);
    const size_t C = static_cast<size_t>(in.channels);
    std::vector<std::vector<float>> ib(C, std::vector<float>(total, 0.f)), ob(C, std::vector<float>(total, 0.f));
    for (size_t c = 0; c < C; ++c) std::copy(in.data[c].begin(), in.data[c].end(), ib[c].begin());
    constexpr size_t chunk = 256;
    std::vector<float*> ip(C), op(C);
    for (size_t p = 0; p < total; p += chunk)
    {
        const size_t m = std::min(chunk, total - p);
        const double src = std::max(0.0, static_cast<double>(p) - lat + static_cast<double>(m) / 2.0);
        st.setTransposeSemitones(static_cast<float>(pm.centsAtExact(src) / 100.0));
        for (size_t c = 0; c < C; ++c) { ip[c] = ib[c].data() + p; op[c] = ob[c].data() + p; }
        st.process(ip.data(), static_cast<int>(m), op.data(), static_cast<int>(m));
    }
    AudioBuffer out;
    out.sampleRate = in.sampleRate;
    out.channels = in.channels;
    out.data.resize(C);
    for (size_t c = 0; c < C; ++c)
        out.data[c].assign(ob[c].begin() + lat, ob[c].begin() + lat + n);
    return out;
}

// ---- correct mode ----------------------------------------------------------------------------
/// The library's humanized correction (hvda/engine/Humanize.h): per-note shift strength x w(length) x
/// (nearest semitone - centre), held inside the note, changing across the source's own transition glide.
PitchMap correctionMap(const std::vector<CrudeNote>& notes, const PitchTrack& track, double sr, HumanizeParams p,
                       std::vector<float>* shifts)
{
    const double strength = p.strength;
    if (shifts)
        for (const auto& n : notes)
        {
            const double c = n.centreCents;
            const double d = static_cast<double>(n.range.end - n.range.start) / sr;
            shifts->push_back(static_cast<float>(strength * humanizeNoteWeight(d, p) * (std::round(c / 100.0) * 100.0 - c)));
        }
    return humanizedCorrection(notes, track, sr, p);
}

// ---- blind pairs ------------------------------------------------------------------------------
void applyGain(AudioBuffer& b, double db)
{
    const float g = static_cast<float>(std::pow(10.0, db / 20.0));
    for (auto& ch : b.data) for (float& v : ch) v *= g;
}

/// Writes X1.wav / X2.wav (a and b in a seed-chosen order, matched to the loudness of `ref`) and key.json.
void writeBlind(const fs::path& dir, AudioBuffer a, AudioBuffer b, const AudioBuffer& ref, const std::string& nameA,
                const std::string& nameB, uint32_t seed)
{
    const double la = integratedLoudnessLufs(a), lb = integratedLoudnessLufs(b), lr = integratedLoudnessLufs(ref);
    if (!std::isfinite(la) || !std::isfinite(lb)) throw std::runtime_error("blind: an output is too quiet to measure loudness");
    double target = std::isfinite(lr) ? lr : la;
    // Keep peaks under 0.98 by lowering the common target (both stay matched to each other).
    const double over = std::max({20.0 * std::log10(std::max(peakOf(a), 1e-9f) / 0.98) + (target - la),
                                  20.0 * std::log10(std::max(peakOf(b), 1e-9f) / 0.98) + (target - lb)});
    if (over > 0) target -= over;
    applyGain(a, target - la);
    applyGain(b, target - lb);
    const double ma = integratedLoudnessLufs(a), mb = integratedLoudnessLufs(b);
    if (std::fabs(ma - mb) > 0.5) throw std::runtime_error("blind: could not match loudness within 0.5 LU");

    std::mt19937 rng(seed);
    const bool swap = (rng() & 1u) != 0;
    writeWav((dir / "X1.wav").string(), swap ? b : a, 24);
    writeWav((dir / "X2.wav").string(), swap ? a : b, 24);
    Json k;
    k.u("seed", seed).s("X1", swap ? nameB : nameA).s("X2", swap ? nameA : nameB);
    k.n("target_lufs", target).n("lufs_" + nameA + "_before", la).n("lufs_" + nameB + "_before", lb);
    k.n("lufs_X_difference_lu", std::fabs(ma - mb)).n("gain_db_" + nameA, target - la).n("gain_db_" + nameB, target - lb);
    k.s("loudness", "ITU-R BS.1770-4 K-weighted integrated loudness with gating, matched to the original; tolerance 0.5 LU");
    k.s("warning", "local listening key; never commit");
    writeText(dir / "key.json", k.dump());
}

uint32_t seedFrom(Args& a)
{
    if (!a.has("seed")) return std::random_device{}();
    try
    {
        const unsigned long long v = std::stoull(a.get("seed"));
        if (v > 0xFFFFFFFFull) throw std::out_of_range("seed");
        return static_cast<uint32_t>(v);
    }
    catch (...) { throw UsageError("--seed needs an integer 0..4294967295"); }
}

void requireSame(const AudioBuffer& x, const AudioBuffer& y, const char* what)
{
    if (x.sampleRate != y.sampleRate || x.channels != y.channels)
        throw std::runtime_error(std::string(what) + ": sample rate / channel count differ");
}

// ---- subcommands ------------------------------------------------------------------------------
int cmdPitch(Args& a, std::ostream& out)
{
    const std::string mode = a.need("mode");
    const fs::path dir = a.need("out-dir");
    const std::string lossless = a.has("lossless") ? a.get("lossless") : "unknown";
    if (lossless != "yes" && lossless != "no" && lossless != "unknown") throw UsageError("--lossless takes yes, no or unknown");
    if (mode != "shift" && mode != "correct") throw UsageError("--mode takes shift or correct");
    const double semis = mode == "shift" ? (a.has("semitones") ? a.num("semitones", 0) : throw UsageError("shift needs --semitones")) : 0.0;
    const double strength = mode == "correct" ? (a.has("strength") ? a.num("strength", 1) : throw UsageError("correct needs --strength")) : 0.0;
    if (strength < 0.0 || strength > 1.0) throw UsageError("--strength is 0..1");
    const HumanizeParams hd;
    const double shortMin = a.num("short-note-min", hd.noCorrectionSec), shortFull = a.num("short-note-full", hd.fullCorrectionSec);
    if (shortMin < 0.0 || shortFull < shortMin) throw UsageError("need 0 <= --short-note-min <= --short-note-full (seconds)");
    const AudioBuffer in = loadExcerpt(a.need("in"), a.num("seconds", 0));
    if (in.frames() == 0) throw std::runtime_error("empty input");

    Analysis an = analyse(in);
    PitchMap pm;
    std::vector<CrudeNote> notes;
    std::vector<float> shifts;
    if (mode == "shift") pm.cents = {{0, static_cast<float>(semis * 100.0)}};
    else
    {
        notes = crudeNotes(an.track, an.segs);
        HumanizeParams hp;
        hp.strength = strength;
        hp.noCorrectionSec = shortMin;
        hp.fullCorrectionSec = shortFull;
        pm = correctionMap(notes, an.track, in.sampleRate, hp, &shifts);
    }

    GrainEngine engine(in.sampleRate);
    TimeMap identity;
    const int64_t outLen = engine.outputLength(in, an.segs, pm, identity);
    AudioBuffer A;
    engine.process(in, an.marks, an.segs, pm, identity, A, 0, outLen);
    if (A.frames() != in.frames()) throw std::runtime_error("HVDA render length differs from the input");
    FormantCorrector(in.sampleRate).apply(in, A, an.track, pm, an.segs, PitchMap{});
    const AudioBuffer B = signalsmithRender(in, pm);

    fs::create_directories(dir);
    writeWav((dir / "A_hvda.wav").string(), A, 24);
    writeWav((dir / "B_signalsmith.wav").string(), B, 24);
    writeWav((dir / "C_original.wav").string(), in, 24);
    writeSegmentsCsv(dir / "segments.csv", an.segs, in.sampleRate);
    writePitchCsv(dir / "pitch.csv", an.track);
    if (mode == "correct")
    {
        std::string s = "start_s,end_s,centre_cents_re_a4,shift_cents\n";
        char b[128];
        for (size_t i = 0; i < notes.size(); ++i)
        {
            std::snprintf(b, sizeof b, "%.5f,%.5f,%.2f,%.2f\n", notes[i].range.start / in.sampleRate,
                          notes[i].range.end / in.sampleRate, static_cast<double>(notes[i].centreCents), static_cast<double>(shifts[i]));
            s += b;
        }
        writeText(dir / "notes.csv", s);
    }

    const SibilantResult sib = sibilantLsd(monoMix(A), an.mono, in.sampleRate, an.segs);
    Json m;
    m.s("tool", "hvda_spike pitch").s("mode", mode);
    if (mode == "shift") m.n("semitones", semis); else m.n("strength", strength).n("notes", static_cast<double>(notes.size())).n("short_note_min_s", shortMin).n("short_note_full_s", shortFull);
    m.n("sample_rate", in.sampleRate).n("channels", in.channels).n("frames", static_cast<double>(in.frames()));
    m.n("sibilant_lsd_db", sib.lsdDb).n("sibilant_frames_measured", sib.frames);
    m.s("sibilant_band", "4-12 kHz, output A_hvda vs original, Unvoiced segments").n("sibilant_threshold_db", 1.0);
    m.b("sibilant_pass", sib.lsdDb < 1.0).s("source_lossless", lossless);
    m.b("sibilant_gate_applies", lossless == "yes");
    m.n("peak_hvda", peakOf(A)).n("peak_signalsmith", peakOf(B)).n("peak_original", peakOf(in));
    writeText(dir / "metrics.json", m.dump());

    if (a.has("blind"))
    {
        const uint32_t seed = seedFrom(a);
        if (a.has("against"))
        {
            AudioBuffer other = readWav(a.get("against"));
            requireSame(other, in, "--against");
            if (other.frames() != in.frames()) throw std::runtime_error("--against differs in length from the excerpt");
            writeBlind(dir, A, other, in, "A_hvda", "against", seed);
        }
        else writeBlind(dir, A, B, in, "A_hvda", "B_signalsmith", seed);
    }
    out << "wrote " << dir.string() << " sibilant_lsd_db=" << num(sib.lsdDb) << "\n";
    return 0;
}

int cmdAlign(Args& a, std::ostream& out)
{
    const fs::path dir = a.need("out-dir");
    AlignParams prm;
    prm.toleranceMs = static_cast<int>(a.num("tolerance-ms", 25));
    const AudioBuffer guide = readWav(a.need("guide"));
    const AudioBuffer dub = readWav(a.need("dub"));
    if (guide.sampleRate != dub.sampleRate) throw std::runtime_error("guide and dub sample rates differ");
    if (a.has("blind") && !a.has("against")) throw UsageError("align --blind needs --against other.wav (e.g. a Flex Time / VocAlign render)");
    const Analysis ga = analyse(guide), da = analyse(dub);

    AlignStats st;
    const TimeMap tm = alignDub(guide, dub, ga.segs, da.segs, prm, &st);
    GrainEngine engine(dub.sampleRate);
    const PitchMap none;
    const int64_t outLen = engine.outputLength(dub, da.segs, none, tm);
    AudioBuffer aligned;
    engine.process(dub, da.marks, da.segs, none, tm, aligned, 0, outLen);

    fs::create_directories(dir);
    writeWav((dir / "aligned.wav").string(), aligned, 24);
    std::string s = "src_sample,out_sample,src_s,out_s\n";
    char b[160];
    for (const auto& k : tm.srcToOut)
    {
        std::snprintf(b, sizeof b, "%lld,%lld,%.5f,%.5f\n", static_cast<long long>(k.first), static_cast<long long>(k.second),
                      k.first / dub.sampleRate, k.second / dub.sampleRate);
        s += b;
    }
    writeText(dir / "timemap.csv", s);
    Json m;
    m.s("tool", "hvda_spike align").n("tolerance_ms", prm.toleranceMs).n("sample_rate", dub.sampleRate);
    m.n("dub_frames", static_cast<double>(dub.frames())).n("aligned_frames", static_cast<double>(aligned.frames()));
    m.n("guide_frames", static_cast<double>(guide.frames())).n("timemap_knots", static_cast<double>(tm.srcToOut.size()));
    m.n("global_offset_samples", static_cast<double>(st.globalOffset)).n("onsets_snapped", st.onsetsSnapped);
    m.n("onsets_unsnapped", st.onsetsUnsnapped);
    writeText(dir / "metrics.json", m.dump());

    if (a.has("blind"))
    {
        AudioBuffer other = readWav(a.get("against"));
        requireSame(other, aligned, "--against");
        writeBlind(dir, aligned, other, dub, "aligned_hvda", "against", seedFrom(a));
    }
    out << "wrote " << dir.string() << "\n";
    return 0;
}

int cmdTrackerr(Args& a, std::ostream& out)
{
    const AudioBuffer in = readWav(a.need("in"));
    const auto ref = readRefCsv(a.need("ref"));
    const auto mono = monoMix(in);
    const PitchTrack track = trackPitch(mono.data(), mono.size(), in.sampleRate);
    const TrackerErrors e = compareTracker(track, ref);
    auto rate = [](size_t x, size_t d) { return d ? static_cast<double>(x) / static_cast<double>(d) : 0.0; };
    Json j;
    j.s("tool", "hvda_spike trackerr").n("ref_frames", static_cast<double>(e.refFrames)).n("skipped_outside_track", static_cast<double>(e.skipped));
    j.n("ref_voiced", static_cast<double>(e.refVoiced)).n("both_voiced", static_cast<double>(e.bothVoiced));
    j.n("octave_errors", static_cast<double>(e.octaveErrors)).n("octave_errors_up", static_cast<double>(e.octaveUp));
    j.n("octave_error_rate", rate(e.octaveErrors, e.bothVoiced)).n("gross_error_rate", rate(e.grossErrors, e.bothVoiced));
    j.n("voicing_misses", static_cast<double>(e.voicingMisses)).n("voicing_false_alarms", static_cast<double>(e.voicingFalseAlarms));
    j.n("voicing_error_rate", rate(e.voicingMisses + e.voicingFalseAlarms, e.refFrames));
    j.n("median_abs_cents", e.medianAbsCents);
    j.s("definitions", "octave error: both voiced, tracker an octave or more off within 50 c; rate over both-voiced frames. "
                       "voicing error: voiced/unvoiced disagreement; rate over reference frames");
    out << j.dump();
    if (a.has("out")) writeText(a.get("out"), j.dump());
    return 0;
}
} // namespace

int runSpike(const std::vector<std::string>& args, std::ostream& out, std::ostream& err)
{
    try
    {
        if (args.empty()) throw UsageError("no subcommand");
        Args a = parseArgs(args, 1);
        int rc;
        if (args[0] == "pitch") rc = cmdPitch(a, out);
        else if (args[0] == "align") rc = cmdAlign(a, out);
        else if (args[0] == "trackerr") rc = cmdTrackerr(a, out);
        else throw UsageError("unknown subcommand " + args[0]);
        for (const auto& kv : a.v)
            if (!a.used.count(kv.first)) err << "warning: ignored --" << kv.first << "\n";
        return rc;
    }
    catch (const UsageError& e)
    {
        err << "hvda_spike: " << e.what() << "\n" << kUsage;
        return 2;
    }
    catch (const std::exception& e)
    {
        err << "hvda_spike: " << e.what() << "\n";
        return 1;
    }
}
} // namespace hvda::spike
