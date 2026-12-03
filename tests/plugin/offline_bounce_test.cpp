#include <catch2/catch_test_macros.hpp>

#include "FakeHost.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

// The playback renderer's processBlock path (PlaybackBlockProcessor: the JUCE shell only adapts
// juce::ReadWriteLock and the ARA region list to it), under a host editing cycle (task-14 fix I4).

using namespace hvda;
using namespace hvda::plugin;
using namespace hvda::test;
using namespace std::chrono_literals;

namespace
{
constexpr auto kWait = 120000ms;

bool bitEqual(float a, float b)
{
    return std::memcmp(&a, &b, sizeof a) == 0;
}

/// juce::ReadWriteLock semantics: a waiting or active writer makes tryEnterRead fail and enterRead block.
class TestLock : public ProcessingLock
{
public:
    bool tryEnterRead() noexcept override
    {
        std::lock_guard<std::mutex> lk(m_);
        if (writer_ || waitingWriters_ != 0)
            return false;
        ++readers_;
        return true;
    }
    void enterRead() noexcept override
    {
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait(lk, [&] { return !writer_ && waitingWriters_ == 0; });
        ++readers_;
    }
    void exitRead() noexcept override
    {
        std::lock_guard<std::mutex> lk(m_);
        --readers_;
        cv_.notify_all();
    }
    void enterWrite()
    {
        std::unique_lock<std::mutex> lk(m_);
        ++waitingWriters_;
        cv_.wait(lk, [&] { return !writer_ && readers_ == 0; });
        --waitingWriters_;
        writer_ = true;
    }
    void exitWrite()
    {
        std::lock_guard<std::mutex> lk(m_);
        writer_ = false;
        cv_.notify_all();
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    int readers_ = 0, waitingWriters_ = 0;
    bool writer_ = false;
};

struct OneRegion : RegionSource
{
    BlockRegion region;
    void collect(std::vector<BlockRegion>& out) override { out.push_back(region); }
};

/// Gain from the strongest pitch knot: the render result reveals which edit it was made for.
float gainFor(const PitchMap& p)
{
    float c = 0.0f;
    for (const auto& k : p.cents)
        c = std::max(c, k.second);
    return 1.0f + c / 1000.0f;
}
} // namespace

TEST_CASE("playback_offline_bounce_reflects_last_edit: the bounce waits outside the lock, blocks on it, never goes silent",
          "[plugin]")
{
    const double sr = 48000.0;
    auto audio = phrase(sr);
    ControllerCore::Config cfg;
    cfg.renderOverride = [](const RenderJobInputs& in, const RenderRegion& r, AudioBuffer& out) {
        std::this_thread::sleep_for(40ms); // slow enough that renders are pending when the bounce asks
        const AudioBuffer& a = *in.source->audio;
        const float g = gainFor(in.pitch);
        out.sampleRate = a.sampleRate;
        out.channels = a.channels;
        out.data.assign(a.data.size(), {});
        for (size_t c = 0; c < a.data.size(); ++c)
        {
            out.data[c].assign(a.data[c].begin() + r.start, a.data[c].begin() + r.end);
            for (auto& v : out.data[c])
                v *= g;
        }
    };
    ControllerCore core(cfg);
    core.sourceCreated(descFor("src", *audio));
    auto mod = core.modificationCreated("mod", "src", std::nullopt);
    core.sampleAccessChanged("src", true, std::make_shared<FakeReader>(audio));
    REQUIRE(core.waitForAnalysisIdle(kWait));

    OneRegion regions;
    regions.region.mod = mod;
    regions.region.timing = RegionTiming{sr, 1000, 1000 + static_cast<int64_t>(audio->frames()), 0.0};
    regions.region.sourceRate = sr;
    PlaybackBlockProcessor proc;
    const int n = 4096;
    proc.prepare(n, 1);
    const SampleRange edited{8000, 16000};
    const int64_t blockStart = regions.region.timing.playbackStart + 9000; // inside the edited note
    std::vector<float> out(static_cast<size_t>(n), 0.5f);
    float* p = out.data();
    TestLock lock;

    // The host's editing cycle: two edits on the same note; the second (+300 cents) is the last word.
    std::atomic<bool> holding{false};
    std::thread host([&] {
        lock.enterWrite(); // willBeginEditing
        holding.store(true);
        core.applyEdit("mod", setNote(edited, 100.0f));
        std::this_thread::sleep_for(50ms);
        core.applyEdit("mod", setNote(edited, 300.0f));
        std::this_thread::sleep_for(100ms);
        lock.exitWrite(); // didEndEditing
    });
    while (!holding.load())
        std::this_thread::yield();

    // Realtime: never blocks while the host edits; that block is silent.
    CHECK(proc.process(core, lock, regions, true, blockStart, n, &p, 1) == PlaybackBlockProcessor::Result::Locked);
    CHECK(std::all_of(out.begin(), out.end(), [](float v) { return v == 0.0f; }));

    // Offline: blocks until the editing cycle ends (a try-lock would have produced a silent block),
    // then waits for the renders of the LAST edit before reading.
    const auto r = proc.process(core, lock, regions, false, blockStart, n, &p, 1, kWait);
    host.join();
    CHECK(r == PlaybackBlockProcessor::Result::Rendered);
    CHECK(core.offlineRenderFailures() == 0);
    const float g = 1.0f + 300.0f / 1000.0f;
    int mismatches = 0;
    for (int i = 0; i < n; ++i)
    {
        const int64_t src = 9000 + i;
        mismatches += bitEqual(out[static_cast<size_t>(i)], audio->data[0][static_cast<size_t>(src)] * g) ? 0 : 1;
    }
    CHECK(mismatches == 0);

    SECTION("a wait that times out is surfaced, and the block still renders what is ready")
    {
        core.applyEdit("mod", setNote(edited, 500.0f)); // pending renders take >= 40 ms
        const auto r2 = proc.process(core, lock, regions, false, blockStart, n, &p, 1, 1ms);
        CHECK(r2 == PlaybackBlockProcessor::Result::WaitFailed);
        CHECK(core.offlineRenderFailures() == 1);
        CHECK(std::any_of(out.begin(), out.end(), [](float v) { return v != 0.0f; })); // not silent
    }
}
