#include <hvda/plugin/SourceAnalysis.h>

#include <hvda/persist/StateCodec.h>

#include <algorithm>
#include <cstring>

namespace hvda::plugin
{
namespace
{
void putLe64(std::vector<uint8_t>& v, uint64_t x)
{
    for (int i = 0; i < 8; ++i)
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
} // namespace

ContentHash contentHash(const AudioBuffer& audio)
{
    std::vector<uint8_t> header;
    uint64_t srBits = 0;
    std::memcpy(&srBits, &audio.sampleRate, sizeof srBits);
    putLe64(header, srBits);
    putLe64(header, static_cast<uint64_t>(audio.data.size()));
    putLe64(header, static_cast<uint64_t>(audio.frames()));
    for (const auto& ch : audio.data)
        putLe64(header, xxh64(reinterpret_cast<const uint8_t*>(ch.data()), ch.size() * sizeof(float), 0));
    ContentHash h{};
    for (uint64_t seed = 0; seed < 4; ++seed)
    {
        const uint64_t d = xxh64(header.data(), header.size(), seed);
        for (int i = 0; i < 8; ++i)
            h[static_cast<size_t>(seed * 8 + static_cast<uint64_t>(i))] = static_cast<uint8_t>(d >> (8 * i));
    }
    return h;
}

std::optional<AnalysedSource> analyseSource(std::shared_ptr<const AudioBuffer> audio, const ContentHash& hash,
                                            const AnalysisProgress& progress, float progressFrom, float progressTo)
{
    if (!audio)
        return std::nullopt;
    const auto report = [&](float f) {
        return !progress || progress(progressFrom + (progressTo - progressFrom) * std::clamp(f, 0.0f, 1.0f));
    };
    AnalysedSource a;
    a.audio = audio;
    a.hash = hash;
    const size_t n = audio->frames();
    const double sr = audio->sampleRate;

    // Mono mix (equal-weight average of the channels).
    std::vector<float> mono(n, 0.0f);
    if (!audio->data.empty())
    {
        const float g = 1.0f / static_cast<float>(audio->data.size());
        for (const auto& ch : audio->data)
            for (size_t i = 0; i < n && i < ch.size(); ++i)
                mono[i] += ch[i] * g;
    }
    if (!report(0.0f))
        return std::nullopt;
    if (n == 0)
    {
        a.track.sampleRate = sr;
        report(1.0f);
        return a;
    }

    // Pitch track in chunks of whole hops; each call returns exactly the frames on the global grid inside
    // its range, equal to a whole-file call (tracker warm-up contract).
    PitchTrackerConfig cfg;
    const int64_t total = static_cast<int64_t>(n);
    const int64_t hop = std::max<int64_t>(1, std::llround(0.005 * sr));
    cfg.hopSamples = static_cast<int>(hop);
    const int64_t chunk = hop * 2000; // ~10 s per call
    PitchTrack track;
    for (int64_t s = 0; s < total; s += chunk)
    {
        const int64_t e = std::min(total, s + chunk);
        PitchTrack part = trackPitch(mono.data(), n, sr, cfg, 0, s, e);
        if (track.frames.empty())
        {
            track.sampleRate = part.sampleRate;
            track.hop = part.hop;
        }
        track.frames.insert(track.frames.end(), part.frames.begin(), part.frames.end());
        if (!report(0.75f * static_cast<float>(e) / static_cast<float>(total)))
            return std::nullopt;
    }
    if (track.hop == 0)
    {
        track.sampleRate = sr;
        track.hop = static_cast<int>(hop);
    }
    a.track = std::move(track);

    a.segments = classifySegments(mono.data(), n, sr, a.track);
    if (!report(0.85f))
        return std::nullopt;
    a.marks = findPitchMarks(mono.data(), n, sr, a.track, a.segments);
    if (!report(0.95f))
        return std::nullopt;
    a.notes = crudeNotes(a.track, a.segments);
    report(1.0f);
    return a;
}
} // namespace hvda::plugin
