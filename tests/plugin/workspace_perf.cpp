// Local perf harness for the workspace (Task 15, step 5). NOT a ctest: frame times only mean something
// on the developer's machine in a Release build.
//
//   build/tests/hvda_ui_perf [--frames N]
//
// Proxy for the on-screen frame time: the whole component tree is painted into a 3840x2160 software
// image (juce::Image + juce::Graphics, the same drawing code the plug-in window runs; it measures the
// CPU cost of our painting but not the window server's compositing). Scenarios:
//   pitch  - Pitch view, 5-minute take, note blobs + pitch curves + ghosted siblings
//   stack  - Stack view, 8 lanes of 5-minute takes (two expanded to Original / Output)
// Each scrolls through a 10 s window and zooms in and out; p50 / p95 / p99 / max frame times are printed
// and the exit code is 1 when p95 >= 16.7 ms.

#include "UiTestSupport.h"

#include <ui/Workspace.h>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace hvda;
using namespace hvda::ui;
using namespace hvda::uitest;

namespace
{
struct Stats
{
    double p50, p95, p99, max;
};

Stats stats(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    const auto at = [&](double q) { return v[std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size())))]; };
    return {at(0.5), at(0.95), at(0.99), v.back()};
}

Stats run(Workspace& ws, juce::Image& img, int frames)
{
    const int64_t sr = 48000;
    TimelineState t;
    t.viewStart = 60 * sr;
    t.viewEnd = 70 * sr; // a 10 s window
    t.cursor = 65 * sr;
    ws.setTimeline(t);
    std::vector<double> ms;
    for (int i = -5; i < frames; ++i) // 5 warm-up frames
    {
        if (i > 0 && i % 40 == 0)
            ws.zoom(i % 80 == 0 ? 0.5 : 2.0);
        ws.scrollByFraction(0.01);
        if (ws.timeline().viewEnd >= 290 * sr)
            ws.scrollByFraction(-0.8);
        const auto t0 = std::chrono::steady_clock::now();
        {
            juce::Graphics g(img);
            ws.paintEntireComponent(g, true);
        }
        const double dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (i >= 0)
            ms.push_back(dt);
    }
    return stats(ms);
}
} // namespace

int main(int argc, char** argv)
{
    int frames = 300;
    const char* pngDir = nullptr; // --png <dir>: also write a 1600x900 screenshot of each scenario
    for (int i = 1; i + 1 < argc; ++i)
    {
        if (std::strcmp(argv[i], "--frames") == 0)
            frames = std::atoi(argv[i + 1]);
        if (std::strcmp(argv[i], "--png") == 0)
            pngDir = argv[i + 1];
    }

    juce::ScopedJuceInitialiser_GUI init;
    juce::Image img(juce::Image::ARGB, 3840, 2160, true);
    bool ok = true;

    for (const char* scenario : {"pitch", "stack"})
    {
        const bool pitch = std::strcmp(scenario, "pitch") == 0;
        std::printf("building %s scenario (5-minute takes)...\n", scenario);
        std::fflush(stdout);
        FakeBackend be;
        std::vector<TrackSnapshot> ts;
        const auto shared = makeAnalysis(300.0);
        const int n = pitch ? 3 : 8;
        for (int i = 0; i < n; ++i)
        {
            auto t = FakeBackend::track("t" + std::to_string(i), 300.0, false);
            t.analysis = shared;
            t.state = plugin::AnalysisState::Ready;
            t.progress = 1.0f;
            // some edits so the overlays / moved blobs are part of the load
            for (int k = 0; k < 40; ++k)
            {
                NoteEdit e;
                e.anchor = shared->notes[static_cast<size_t>(k * 7) % shared->notes.size()].range;
                e.pitchCents = 50.0f + static_cast<float>(k);
                t.noteEdits.push_back(e);
            }
            t.editRevision = 1;
            ts.push_back(std::move(t));
        }
        be.set(ts);
        Workspace ws;
        ws.setSize(3840, 2160);
        ws.setBackend(&be);
        const bool built = pumpUntil([&] {
            if (ws.pendingJobs() != 0)
                return false;
            for (const auto& t : ws.tracks())
                if (!t->view || !t->output)
                    return false;
            return true;
        }, 120000);
        if (!built)
        {
            std::printf("FAILED: views did not build\n");
            return 2;
        }
        if (pitch)
        {
            ws.focusTrack("t0");
            ws.setMode(Workspace::Mode::Pitch);
        }
        else
        {
            ws.setExpanded("t1", true);
            ws.setExpanded("t5", true);
        }
        if (pngDir != nullptr)
        {
            ws.setSize(1600, 900);
            TimelineState v;
            v.viewStart = 60 * 48000;
            v.viewEnd = 70 * 48000;
            v.cursor = 64 * 48000;
            ws.setTimeline(v);
            juce::Image shot(juce::Image::ARGB, 1600, 900, true);
            {
                juce::Graphics g(shot);
                ws.paintEntireComponent(g, true);
            }
            juce::File f = juce::File(pngDir).getChildFile(juce::String(scenario) + ".png");
            f.deleteFile();
            juce::FileOutputStream out(f);
            juce::PNGImageFormat().writeImageToStream(shot, out);
            ws.setSize(3840, 2160);
        }
        const Stats s = run(ws, img, frames);
        std::printf("%-6s 3840x2160  %d frames  p50 %.2f ms  p95 %.2f ms  p99 %.2f ms  max %.2f ms  [%s]\n", scenario, frames, s.p50,
                    s.p95, s.p99, s.max, s.p95 < 16.7 ? "PASS" : "FAIL");
        ok = ok && s.p95 < 16.7;
    }
    return ok ? 0 : 1;
}
