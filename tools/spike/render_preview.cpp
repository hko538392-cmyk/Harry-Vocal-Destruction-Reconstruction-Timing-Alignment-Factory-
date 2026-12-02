// Early listening render: real vocal stems -> analysis -> TD-PSOLA at constant pitch offsets.
// Offline tool; allocation and I/O are fine here. No DSP lives in this file.
#include <hvda/analysis/PitchMarks.h>
#include <hvda/analysis/PitchTrack.h>
#include <hvda/analysis/Segments.h>
#include <hvda/engine/GrainEngine.h>
#include <hvda/engine/Maps.h>
#include <hvda/io/Wav.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace hvda;

namespace
{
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

std::string trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

struct Stats
{
    bool finite = true;
    float peak = 0.f;
    size_t clipped = 0;
};

Stats measure(const AudioBuffer& b)
{
    Stats s;
    for (const auto& ch : b.data)
        for (float v : ch)
        {
            if (!std::isfinite(v)) { s.finite = false; continue; }
            float a = std::fabs(v);
            s.peak = std::max(s.peak, a);
            if (a > 1.0f) ++s.clipped;
        }
    return s;
}

std::string centsLabel(float c)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%+g", c);
    return buf;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::cerr << "usage: hvda_render_preview <list-file> [--cents=-200,200] [--seconds=30] [--out=preview]\n";
        return 2;
    }
    std::string listPath = argv[1];
    std::vector<float> centsList = {-200.f, 200.f};
    double seconds = 30.0;
    std::string outName = "preview"; // folder under the git-ignored tools/spike/out/
    for (int i = 2; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a.rfind("--cents=", 0) == 0)
        {
            centsList.clear();
            std::stringstream ss(a.substr(8));
            std::string tok;
            while (std::getline(ss, tok, ',')) if (!trim(tok).empty()) centsList.push_back(std::stof(tok));
        }
        else if (a.rfind("--seconds=", 0) == 0)
            seconds = std::stod(a.substr(10));
        else if (a.rfind("--out=", 0) == 0)
            outName = a.substr(6);
        else { std::cerr << "unknown argument " << a << "\n"; return 2; }
    }

    std::ifstream list(listPath);
    if (!list) { std::cerr << "cannot open list file " << listPath << "\n"; return 2; }
    std::vector<std::string> inputs;
    for (std::string line; std::getline(list, line);)
    {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        inputs.push_back(line);
    }

    if (outName.empty() || outName.find('/') != std::string::npos || outName.find("..") != std::string::npos)
    {
        std::cerr << "--out takes a plain folder name under tools/spike/out/\n";
        return 2;
    }
    const fs::path outDir = fs::path("tools/spike/out") / outName;
    fs::create_directories(outDir);
    std::ofstream index(outDir / "index.txt");

    int failures = 0;
    for (size_t n = 0; n < inputs.size(); ++n)
    {
        char idbuf[16];
        std::snprintf(idbuf, sizeof idbuf, "p%02zu", n + 1);
        const std::string id = idbuf;
        index << id << "\t" << inputs[n] << "\n";
        index.flush();
        try
        {
            AudioBuffer full = readWav(inputs[n]);
            const size_t total = full.frames();
            // Skip leading digital silence.
            size_t first = 0;
            while (first < total)
            {
                bool nz = false;
                for (const auto& ch : full.data) if (ch[first] != 0.f) { nz = true; break; }
                if (nz) break;
                ++first;
            }
            size_t len = std::min(total - first, static_cast<size_t>(seconds * full.sampleRate));
            // Keep the excerpt start on the hop grid is unnecessary: it is its own source (startSample = 0).
            AudioBuffer in;
            in.sampleRate = full.sampleRate;
            in.channels = full.channels;
            in.data.resize(full.channels);
            for (int c = 0; c < full.channels; ++c)
                in.data[c].assign(full.data[c].begin() + first, full.data[c].begin() + first + len);

            std::vector<float> mid(len, 0.f);
            for (size_t i = 0; i < len; ++i)
            {
                double s = 0;
                for (int c = 0; c < in.channels; ++c) s += in.data[c][i];
                mid[i] = static_cast<float>(s / in.channels);
            }

            const auto t0 = std::chrono::steady_clock::now();
            PitchTrack track = trackPitch(mid.data(), len, in.sampleRate);
            std::vector<Segment> segs = classifySegments(mid.data(), len, in.sampleRate, track);
            PitchMarks marks = findPitchMarks(mid.data(), len, in.sampleRate, track, segs);
            const auto tAnalysis = std::chrono::steady_clock::now();

            // Segment listing + class percentages.
            double pct[5] = {0, 0, 0, 0, 0};
            {
                std::ofstream sf(outDir / (id + "__segments.txt"));
                sf << "# start_s,end_s,class\n";
                for (const auto& s : segs)
                {
                    pct[static_cast<int>(s.cls)] += double(s.end - s.start);
                    char buf[96];
                    std::snprintf(buf, sizeof buf, "%.4f,%.4f,%s\n", s.start / in.sampleRate, s.end / in.sampleRate,
                                  className(s.cls));
                    sf << buf;
                }
            }
            for (double& p : pct) p = len ? 100.0 * p / double(len) : 0.0;

            writeWav((outDir / (id + "__orig.wav")).string(), in, 24);
            Stats so = measure(in);

            GrainEngine engine(in.sampleRate);
            std::string issues;
            double renderSec = 0;
            std::string perRender;
            for (float cents : centsList)
            {
                PitchMap pm;
                pm.cents = {{0, cents}};
                TimeMap tm; // identity
                const int64_t outLen = engine.outputLength(in, segs, pm, tm);
                const auto r0 = std::chrono::steady_clock::now();
                AudioBuffer out;
                engine.process(in, marks, segs, pm, tm, out, 0, outLen);
                renderSec += std::chrono::duration<double>(std::chrono::steady_clock::now() - r0).count();
                Stats st = measure(out);
                char buf[160];
                std::snprintf(buf, sizeof buf, " %sc:peak=%.3f", centsLabel(cents).c_str(), st.peak);
                perRender += buf;
                if (!st.finite) issues += " NaN/Inf@" + centsLabel(cents);
                if (st.clipped) issues += " clipped(" + std::to_string(st.clipped) + ")@" + centsLabel(cents);
                if (outLen != static_cast<int64_t>(len))
                    issues += " length(" + std::to_string(outLen) + "!=" + std::to_string(len) + ")@" + centsLabel(cents);
                if (out.frames() != static_cast<size_t>(outLen)) issues += " outframes@" + centsLabel(cents);
                writeWav((outDir / (id + "__" + centsLabel(cents) + "c.wav")).string(), out, 24);
            }
            const double analysisSec = std::chrono::duration<double>(tAnalysis - t0).count();
            std::printf("%s dur=%.2fs ch=%d sr=%.0f | Voiced %.1f%% Creak %.1f%% Unvoiced %.1f%% Breath %.1f%% Silence %.1f%% | marks=%zu | analysis %.2fs render %.2fs | orig peak %.3f%s%s%s\n",
                        id.c_str(), len / in.sampleRate, in.channels, in.sampleRate, pct[3], pct[4], pct[2], pct[1],
                        pct[0], marks.marks.size(), analysisSec, renderSec, so.peak, perRender.c_str(),
                        issues.empty() ? "" : " | ISSUES:", issues.c_str());
            if (!issues.empty()) ++failures;
            std::fflush(stdout);
        }
        catch (const std::exception& e)
        {
            std::printf("%s FAILED: %s\n", id.c_str(), e.what());
            ++failures;
        }
    }
    return failures ? 1 : 0;
}
