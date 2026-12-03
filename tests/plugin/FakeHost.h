#pragma once

// A fake ARA host layer for the controller-adapter tests. The ARA TestHost cannot be built with the
// Command Line Tools (ledger ruling), so these tests drive hvda::plugin::ControllerCore in the order an
// ARA host drives the JUCE shell: create sources, enable sample access, create modifications, edit,
// store, restore with archive-ID remapping, change source content, render playback regions.

#include "Signals.h"

#include <hvda/plugin/ControllerCore.h>
#include <hvda/plugin/PlaybackCore.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <vector>

namespace hvda::test
{
/// Host-side sample reader over an in-memory buffer whose content the "host" can swap.
class FakeReader : public plugin::SourceReader
{
public:
    explicit FakeReader(std::shared_ptr<const AudioBuffer> audio) : audio_(std::move(audio)) {}

    bool read(int64_t start, int64_t n, float* const* out, int channels) override
    {
        reads.fetch_add(1);
        std::shared_ptr<const AudioBuffer> a;
        {
            std::lock_guard<std::mutex> lk(mu_);
            a = audio_;
        }
        const int64_t len = static_cast<int64_t>(a->frames());
        if (start < 0 || start + n > len)
            return false;
        for (int c = 0; c < channels; ++c)
        {
            const auto& src = a->data[static_cast<size_t>(std::min<int>(c, static_cast<int>(a->data.size()) - 1))];
            std::memcpy(out[c], src.data() + start, static_cast<size_t>(n) * sizeof(float));
        }
        return true;
    }

    void setAudio(std::shared_ptr<const AudioBuffer> a)
    {
        std::lock_guard<std::mutex> lk(mu_);
        audio_ = std::move(a);
    }

    std::atomic<int> reads{0};

private:
    std::mutex mu_;
    std::shared_ptr<const AudioBuffer> audio_;
};

inline plugin::SourceDesc descFor(const std::string& id, const AudioBuffer& a)
{
    plugin::SourceDesc d;
    d.persistentId = id;
    d.sampleRate = a.sampleRate;
    d.channels = static_cast<int>(a.data.size());
    d.length = static_cast<int64_t>(a.frames());
    return d;
}

/// A short sung-like phrase: two vowels on different pitches with a gap (mono).
inline std::shared_ptr<const AudioBuffer> phrase(double sr, double f0a = 220.0, double f0b = 330.0, double sec = 0.4)
{
    namespace sig = hvda::signals;
    const std::array<double, 3> fm = {700.0, 1200.0, 2600.0};
    return std::make_shared<const AudioBuffer>(
        sig::concat({sig::silence(0.1, sr), sig::vowel(f0a, fm, sec, sr), sig::silence(0.1, sr), sig::vowel(f0b, fm, sec, sr),
                     sig::silence(0.1, sr)}));
}

inline std::shared_ptr<const AudioBuffer> stereoOf(const AudioBuffer& mono, float rightGain = 0.5f)
{
    auto b = std::make_shared<AudioBuffer>(mono);
    b->channels = 2;
    b->data.resize(2);
    b->data[1] = mono.data[0];
    for (auto& x : b->data[1])
        x *= rightGain;
    return b;
}

inline EditOp setNote(SampleRange r, float cents)
{
    NoteEdit e;
    e.anchor = r;
    e.pitchCents = cents;
    EditOp op;
    op.type = OpType::SetNote;
    op.range = r;
    op.payload = encodeSetNote(e);
    return op;
}

/// A unique, empty temp directory removed on destruction.
struct TempDir
{
    std::filesystem::path path;
    TempDir()
    {
        std::random_device rd;
        path = std::filesystem::temp_directory_path() / ("hvda_plugin_test_" + std::to_string(rd()) + std::to_string(rd()));
        std::filesystem::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

/// Renders a host range of one region in blocks; returns planar output (outChannels x n).
inline std::vector<std::vector<float>> renderRegion(plugin::RegionRenderer& rr, const plugin::ModHandle& mod,
                                                     const plugin::RegionTiming& t, int64_t from, int64_t n,
                                                     int outChannels, int block, bool* allOk = nullptr)
{
    std::vector<std::vector<float>> out(static_cast<size_t>(outChannels), std::vector<float>(static_cast<size_t>(n), 0.0f));
    std::vector<float*> ptrs(static_cast<size_t>(outChannels));
    bool ok = true;
    for (int64_t p = 0; p < n; p += block)
    {
        const int m = static_cast<int>(std::min<int64_t>(block, n - p));
        for (int c = 0; c < outChannels; ++c)
            ptrs[static_cast<size_t>(c)] = out[static_cast<size_t>(c)].data() + p;
        ok = rr.render(mod, t, from + p, m, ptrs.data(), outChannels, true) && ok;
    }
    if (allOk)
        *allOk = ok;
    return out;
}
} // namespace hvda::test
