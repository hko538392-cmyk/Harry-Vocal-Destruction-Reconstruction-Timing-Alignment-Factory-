#pragma once

// Shared by the workspace tests and the local perf harness: a fake WorkspaceBackend and synthetic
// analyses (no audio files; everything is generated).

#include <ui/WorkspaceBackend.h>

#include <juce_events/juce_events.h>

#include <atomic>
#include <cmath>
#include <mutex>

namespace hvda::uitest
{
using namespace hvda;
using namespace hvda::ui;

/// A synthetic vocal-ish take: notes of 0.35 s with a short gap, centres walking through a scale, a
/// sine at the note pitch whose level varies per note. Returns the analysis (audio, pitch track, notes).
inline std::shared_ptr<const plugin::AnalysedSource> makeAnalysis(double seconds, double sr = 48000.0, int seed = 0)
{
    auto a = std::make_shared<plugin::AnalysedSource>();
    auto audio = std::make_shared<AudioBuffer>();
    audio->sampleRate = sr;
    audio->channels = 1;
    const int64_t frames = static_cast<int64_t>(seconds * sr);
    audio->data.assign(1, std::vector<float>(static_cast<size_t>(frames), 0.0f));
    a->track.sampleRate = sr;
    a->track.hop = static_cast<int>(std::lround(0.005 * sr));
    static const int scale[] = {0, 2, 4, 5, 7, 9, 11, 12, 11, 9, 7, 5, 4, 2};
    const int64_t noteLen = static_cast<int64_t>(0.35 * sr), gap = static_cast<int64_t>(0.05 * sr);
    int k = seed;
    double phase = 0.0;
    for (int64_t pos = static_cast<int64_t>(0.1 * sr); pos + noteLen < frames; pos += noteLen + gap, ++k)
    {
        const float cents = static_cast<float>(scale[k % 14] * 100 - 300);
        const float hz = 440.0f * std::pow(2.0f, cents / 1200.0f);
        const float level = 0.08f + 0.05f * static_cast<float>(k % 5);
        CrudeNote n;
        n.range = {pos, pos + noteLen};
        n.centreCents = cents;
        a->notes.push_back(n);
        for (int64_t i = 0; i < noteLen; ++i)
        {
            phase += 2.0 * 3.14159265358979 * hz / sr;
            audio->data[0][static_cast<size_t>(pos + i)] = level * static_cast<float>(std::sin(phase));
        }
    }
    for (int64_t p = 0; p < frames; p += a->track.hop)
    {
        PitchFrame f;
        f.samplePos = p;
        for (const auto& n : a->notes)
            if (p >= n.range.start && p < n.range.end)
            {
                f.voiced = true;
                f.confidence = 1.0f;
                f.hz = 440.0f * std::pow(2.0f, (n.centreCents + 15.0f * std::sin(static_cast<float>(p) / 3000.0f)) / 1200.0f);
            }
        a->track.frames.push_back(f);
    }
    a->audio = audio;
    return a;
}

class FakeBackend : public WorkspaceBackend
{
public:
    uint64_t generation() const noexcept override { return gen_.load(); }

    std::vector<TrackSnapshot> tracks() override
    {
        std::lock_guard<std::mutex> lk(mu_);
        return tracks_;
    }

    /// Any thread.
    void set(std::vector<TrackSnapshot> t)
    {
        {
            std::lock_guard<std::mutex> lk(mu_);
            tracks_ = std::move(t);
        }
        gen_.fetch_add(1);
    }
    template <class F>
    void mutate(F&& f)
    {
        {
            std::lock_guard<std::mutex> lk(mu_);
            f(tracks_);
        }
        gen_.fetch_add(1);
    }

    static TrackSnapshot track(const std::string& id, double seconds, bool analysed, int seed = 0, int64_t offset = 0)
    {
        TrackSnapshot t;
        t.id = id;
        t.name = juce::String(id);
        t.sampleRate = 48000.0;
        t.length = static_cast<int64_t>(seconds * 48000.0);
        t.timelineOffset = offset;
        if (analysed)
        {
            t.analysis = makeAnalysis(seconds, 48000.0, seed);
            t.state = plugin::AnalysisState::Ready;
            t.progress = 1.0f;
        }
        else
        {
            t.state = plugin::AnalysisState::Analysing;
            t.progress = 0.3f;
        }
        return t;
    }

    bool applyNoteEdit(const TrackId& id, const NoteEdit& e) override
    {
        mutate([&](std::vector<TrackSnapshot>& ts) {
            for (auto& t : ts)
                if (t.id == id)
                {
                    bool found = false;
                    for (auto& x : t.noteEdits)
                        if (x.anchor == e.anchor)
                        {
                            x = e;
                            found = true;
                        }
                    if (!found)
                        t.noteEdits.push_back(e);
                    ++t.editRevision;
                    t.canUndo = true;
                }
        });
        ++edits;
        lastEdit = e;
        return true;
    }
    bool undo(const TrackId& id) override
    {
        ++undos;
        mutate([&](std::vector<TrackSnapshot>& ts) {
            for (auto& t : ts)
                if (t.id == id && !t.noteEdits.empty())
                {
                    t.noteEdits.pop_back();
                    ++t.editRevision;
                    t.canUndo = !t.noteEdits.empty();
                    t.canRedo = true;
                }
        });
        return true;
    }
    bool redo(const TrackId&) override
    {
        ++redos;
        return true;
    }
    void setMuted(const TrackId& id, bool on) override
    {
        mutate([&](std::vector<TrackSnapshot>& ts) {
            for (auto& t : ts)
                if (t.id == id)
                    t.muted = on;
        });
    }
    void setSoloed(const TrackId& id, bool on) override
    {
        mutate([&](std::vector<TrackSnapshot>& ts) {
            for (auto& t : ts)
                if (t.id == id)
                    t.soloed = on;
        });
    }
    bool readOutput(const TrackId& id, int64_t start, int n, float* dst) const override
    {
        outputReads.fetch_add(1);
        if (failOutput.load())
            return false;
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& t : tracks_)
            if (t.id == id && t.analysis && t.analysis->audio)
            {
                const auto& d = t.analysis->audio->data[0];
                for (int i = 0; i < n; ++i)
                    dst[i] = (start + i >= 0 && start + i < static_cast<int64_t>(d.size())) ? d[static_cast<size_t>(start + i)] * 0.7f : 0.0f;
                return true;
            }
        return false;
    }
    bool canAudition() const override { return audition; }
    bool auditionOriginal() const override { return original.load(); }
    void setAuditionOriginal(bool on) override { original.store(on); }
    bool recoveryAvailable() const override { return recovery.load(); }
    bool recoveryHasCopy() const override { return recoveryCopy.load(); }
    bool acceptRecovery() override
    {
        accepted.fetch_add(1);
        recovery.store(false);
        return true;
    }
    void dismissRecovery() override
    {
        dismissed.fetch_add(1);
        recovery.store(false);
    }
    std::atomic<bool> recovery{false}, recoveryCopy{true};
    std::atomic<int> accepted{0}, dismissed{0};

    bool audition = true;
    std::atomic<bool> failOutput{false};        ///< readOutput() fails (the core could not read the processed audio)
    mutable std::atomic<int> outputReads{0};    ///< readOutput() calls so far
    std::atomic<bool> original{false};
    std::atomic<int> edits{0}, undos{0}, redos{0};
    NoteEdit lastEdit;

private:
    mutable std::mutex mu_;
    std::vector<TrackSnapshot> tracks_;
    std::atomic<uint64_t> gen_{1};
};

/// Runs the message loop until `pred()` or the timeout. True if pred() held.
template <class Pred>
bool pumpUntil(Pred pred, int timeoutMs = 20000)
{
    const auto t0 = juce::Time::getMillisecondCounter();
    while (!pred())
    {
        if (static_cast<int>(juce::Time::getMillisecondCounter() - t0) > timeoutMs)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    }
    return true;
}
} // namespace hvda::uitest
