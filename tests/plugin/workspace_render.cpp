// Renders the real editor (the Workspace that fills both editors' windows) with sample content to PNG, to
// check the design by eye. NOT a ctest.
//
//   build/tests/hvda_ui_render <output dir> [pixel scale, default 2]
//
// Writes real_1100.png (1100x700 window), real_900.png (900x560) and real_3840.png (3840x2400 at 1x), plus
// real_edit.png (Edit mode with an edited note), real_logic.png (one captured take, a long peer report with
// errors) and real_empty.png.

#include "UiTestSupport.h"

#include <ui/Workspace.h>

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdio>

using namespace hvda;
using namespace hvda::ui;
using namespace hvda::uitest;

namespace
{
constexpr double kSr = 48000.0;
constexpr double kPi = 3.14159265358979;

struct Syllable
{
    double from, to, level, cents; ///< seconds, 0..1, cents re A4
};
const Syllable kPhrase[] = {{0.14, 0.69, 0.5, -500}, {0.77, 1.34, 0.8, -400}, {1.43, 2.60, 1.0, -200}, {3.43, 3.86, 0.55, -400},
                            {3.94, 4.71, 0.8, -500}, {4.86, 6.66, 0.95, 0},   {7.11, 7.77, 0.7, -400}, {7.86, 8.86, 0.9, -200}};

/// A sung-sounding take: syllables with a scoop into each note and vibrato on the long ones.
std::shared_ptr<const plugin::AnalysedSource> sing(int seed, double late, double transpose)
{
    auto a = std::make_shared<plugin::AnalysedSource>();
    auto audio = std::make_shared<AudioBuffer>();
    audio->sampleRate = kSr;
    audio->channels = 1;
    const auto frames = static_cast<int64_t>(9.2 * kSr);
    audio->data.assign(1, std::vector<float>(static_cast<size_t>(frames), 0.0f));
    a->track.sampleRate = kSr;
    a->track.hop = 240;
    juce::Random rng(seed + 11);
    std::vector<float> hz(static_cast<size_t>(frames), 0.0f);
    for (const auto& s : kPhrase)
    {
        const auto from = static_cast<int64_t>((s.from + late) * kSr), to = std::min(frames, static_cast<int64_t>((s.to + late) * kSr));
        CrudeNote n;
        n.range = {from, to};
        n.centreCents = static_cast<float>(s.cents + transpose);
        a->notes.push_back(n);
        double phase = 0.0, grain = 1.0;
        for (int64_t i = from; i < to; ++i)
        {
            const double u = static_cast<double>(i - from) / static_cast<double>(to - from), t = static_cast<double>(i - from) / kSr;
            double c = s.cents + transpose - (u < 0.16 ? (1.0 - u / 0.16) * 90.0 : 0.0);
            if (s.to - s.from > 0.9 && u > 0.35)
                c += std::sin(t * 2.0 * kPi * 5.2 + seed) * 45.0 * std::min(1.0, (u - 0.35) / 0.25);
            const double f = 440.0 * std::pow(2.0, c / 1200.0);
            hz[static_cast<size_t>(i)] = static_cast<float>(f);
            phase += 2.0 * kPi * f / kSr;
            if ((i - from) % 3600 == 0)
                grain = 0.7 + 0.3 * rng.nextDouble();
            const double env = std::min(1.0, u * 8.0) * (u > 0.65 ? std::max(0.1, (1.0 - u) / 0.35) : 1.0);
            const double wave = std::sin(phase) + 0.4 * std::sin(2 * phase) + 0.2 * std::sin(3 * phase) + 0.25 * (rng.nextDouble() - 0.5);
            audio->data[0][static_cast<size_t>(i)] = static_cast<float>(0.28 * s.level * env * grain * wave);
        }
    }
    for (int64_t p = 0; p < frames; p += a->track.hop)
    {
        PitchFrame f;
        f.samplePos = p;
        if (hz[static_cast<size_t>(p)] > 0.0f)
        {
            f.voiced = true;
            f.confidence = 1.0f;
            f.hz = hz[static_cast<size_t>(p)];
        }
        a->track.frames.push_back(f);
    }
    a->audio = audio;
    return a;
}

TrackSnapshot take(const juce::String& id, const juce::String& name, int seed, double late, double transpose)
{
    TrackSnapshot t;
    t.id = id.toStdString();
    t.name = name;
    t.sampleRate = kSr;
    t.analysis = sing(seed, late, transpose);
    t.length = static_cast<int64_t>(t.analysis->audio->frames());
    t.state = plugin::AnalysisState::Ready;
    t.progress = 1.0f;
    return t;
}

class SampleBackend : public FakeBackend
{
public:
    juce::String statusLine() override { return line; }
    bool statusIsWarning() override { return warning; }
    juce::String line;
    bool warning = false;
};

class SyncSample : public SampleBackend
{
public:
    bool syncAvailable() const override { return true; }
    SyncView syncView() override { return view; }
    SyncView view;
};

juce::Button* findButton(juce::Component& c, const juce::String& text)
{
    if (auto* b = dynamic_cast<juce::Button*>(&c))
        if (b->getButtonText() == text)
            return b;
    for (auto* child : c.getChildren())
        if (auto* b = findButton(*child, text))
            return b;
    return nullptr;
}

bool write(Workspace& ws, int w, int h, float scale, const juce::File& file)
{
    ws.setSize(w, h);
    juce::Image img(juce::Image::ARGB, juce::roundToInt(w * scale), juce::roundToInt(h * scale), true);
    {
        juce::Graphics g(img);
        g.addTransform(juce::AffineTransform::scale(scale));
        ws.paintEntireComponent(g, true);
    }
    file.deleteFile();
    juce::FileOutputStream out(file);
    const bool ok = out.openedOk() && juce::PNGImageFormat().writeImageToStream(img, out);
    std::printf("%s %s (%dx%d window)\n", ok ? "wrote" : "FAILED", file.getFullPathName().toRawUTF8(), w, h);
    return ok;
}

bool ready(Workspace& ws)
{
    return pumpUntil([&] {
        if (ws.pendingJobs() != 0)
            return false;
        for (const auto& t : ws.tracks())
            if (!t->view)
                return false;
        return true;
    });
}

void place(Workspace& ws, double cursorSeconds)
{
    TimelineState t;
    t.viewStart = 0;
    t.viewEnd = static_cast<int64_t>(9.2 * kSr);
    t.cursor = static_cast<int64_t>(cursorSeconds * kSr);
    ws.setTimeline(t);
}
} // namespace

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 2)
    {
        std::printf("usage: hvda_ui_render <output dir> [pixel scale]\n");
        return 2;
    }
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile(argv[1]);
    dir.createDirectory();
    const float scale = argc > 2 ? juce::String(argv[2]).getFloatValue() : 2.0f;
    std::printf("fonts: %s / %s / %s\n", Theme::displayTypefaceName().toRawUTF8(), Theme::uiTypefaceName().toRawUTF8(),
                Theme::monoTypefaceName().toRawUTF8());
    bool ok = true;
    {
        SampleBackend be;
        be.line = "0:00.0-0:09.2 ready";
        be.set({take("lead", "Lead vox", 0, 0.0, 0.0), take("dbl-l", "Dbl L", 1, 0.07, 0.0), take("dbl-r", "Dbl R", 2, -0.05, 0.0),
                take("harm", "Harmony", 3, 0.04, 400.0)});
        Workspace ws;
        ws.setSize(1100, 700);
        ws.setBackend(&be);
        ok = ready(ws) && ok;
        ws.focusTrack("dbl-l");
        place(ws, 2.93);
        ws.selectNote(ws.find("dbl-l")->view->notes[5].range);
        ok = write(ws, 1100, 700, scale, dir.getChildFile("real_1100.png")) && ok;
        ok = write(ws, 900, 560, scale, dir.getChildFile("real_900.png")) && ok;
        ok = write(ws, 3840, 2400, 1.0f, dir.getChildFile("real_3840.png")) && ok;

        ws.setSize(1100, 700);
        ws.setMode(Workspace::Mode::Pitch);
        const auto note = ws.find("dbl-l")->view->notes[2].range;
        ws.setNotePitchOffset("dbl-l", note, 130.0f);
        ws.selectNote(note);
        pumpUntil([&] { return ws.pendingJobs() == 0 && ws.find("dbl-l")->output != nullptr; });
        ok = write(ws, 1100, 700, scale, dir.getChildFile("real_edit.png")) && ok;
    }
    {
        SampleBackend be;
        be.line = "Cannot write the capture file in /Users/someone/Music/HVDA/Captures/3f9c2a7e-51d0-4b8e-9a61-0c4d2f7b8e15  |  "
                  "0:00.0-0:09.2 ready";
        be.warning = true;
        be.set({take("capture", "Lead Vocal (comp)", 0, 0.0, 0.0)});
        Workspace ws;
        ws.setSize(900, 560);
        ws.setBackend(&be);
        ws.setPeerStatus("Peers: 3 (same process 1, other process 2): Lead Vocal (comp) (this) [9.2 s], Dbl L [read failed: open: Operation "
                         "not permitted], Dbl R [no capture] heartbeat-write-error=\"rename: Operation not permitted\" "
                         "skipped-stale=2(41.0s) skipped-bad=0 skipped-future=0");
        ok = ready(ws) && ok;
        place(ws, 1.0);
        ok = write(ws, 900, 560, scale, dir.getChildFile("real_logic.png")) && ok;
    }
    // the Lead page and the lane badge, in each state
    struct Case
    {
        const char* file;
        int w, h;
        SyncBadge badge;
        bool failed, isLead, manual, canMake;
        const char* lead;
        const char* line;
    };
    const Case cases[] = {
        {"real_lead_aligned.png", 1100, 700, SyncBadge::Aligned, false, false, false, true, "Lead Vocal",
         "Aligned to Lead Vocal (moves it up to 38 ms)"},
        {"real_lead_failed.png", 900, 560, SyncBadge::Failed, true, false, false, true, "Lead Vocal",
         "Could not align: the lead's capture file could not be read (it may still be written by the other instance, or it was "
         "moved): the next try is automatic, nothing is changed in your recording"},
        {"real_lead_leader.png", 900, 560, SyncBadge::Lead, false, true, true, true, "",
         "This track is the lead (chosen by you)"},
        {"real_lead_waiting.png", 1100, 700, SyncBadge::None, false, false, false, false, "",
         "Waiting for other vocals: put HVDA Editor for Logic on the other vocal tracks"},
    };
    for (const auto& c : cases)
    {
        SyncSample be;
        be.set({take("capture", "Dbl L", 1, 0.06, 0.0)});
        be.view.badge = c.badge;
        be.view.failed = c.failed;
        be.view.isLead = c.isLead;
        be.view.leadIsManual = c.manual;
        be.view.canMakeLead = c.canMake;
        be.view.leadName = c.lead;
        be.view.line = c.line;
        Workspace ws;
        ws.setSize(c.w, c.h);
        ws.setBackend(&be);
        ok = ready(ws) && ok;
        // the lane badge comes from the track snapshot
        be.mutate([&](std::vector<TrackSnapshot>& ts) { ts[0].syncBadge = c.badge; });
        ws.refresh();
        place(ws, 1.0);
        if (auto* tab = findButton(ws, "Lead"))
            tab->onClick();
        ok = write(ws, c.w, c.h, scale, dir.getChildFile(c.file)) && ok;
    }
    {
        SampleBackend be;
        be.line = "Play the track once to load it";
        Workspace ws;
        ws.setSize(1100, 700);
        ws.setBackend(&be);
        ok = write(ws, 1100, 700, scale, dir.getChildFile("real_empty.png")) && ok;
    }
    return ok ? 0 : 1;
}
