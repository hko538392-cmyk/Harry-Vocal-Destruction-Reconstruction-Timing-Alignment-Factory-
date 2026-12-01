#include <hvda/io/Wav.h>

#define DR_WAV_IMPLEMENTATION
#include <dr_wav.h>

#include <cstdint>
#include <memory>
#include <stdexcept>

namespace hvda
{
AudioBuffer readWav(const std::string& path)
{
    drwav wav;
    if (!drwav_init_file(&wav, path.c_str(), nullptr))
        throw std::runtime_error("readWav: cannot open or parse " + path);
    struct Closer
    {
        drwav* w;
        ~Closer() { drwav_uninit(w); }
    } closer{&wav};

    AudioBuffer out;
    out.sampleRate = static_cast<double>(wav.sampleRate);
    out.channels = static_cast<int>(wav.channels);
    const size_t frames = static_cast<size_t>(wav.totalPCMFrameCount);
    std::vector<float> interleaved(frames * wav.channels);
    const size_t got = static_cast<size_t>(drwav_read_pcm_frames_f32(&wav, frames, interleaved.data()));
    if (got != frames)
        throw std::runtime_error("readWav: truncated data in " + path);

    out.data.assign(static_cast<size_t>(out.channels), std::vector<float>(frames));
    for (size_t i = 0; i < frames; ++i)
        for (int c = 0; c < out.channels; ++c)
            out.data[static_cast<size_t>(c)][i] = interleaved[i * static_cast<size_t>(out.channels) + static_cast<size_t>(c)];
    return out;
}

void writeWav(const std::string& path, const AudioBuffer& buffer, int bitDepth)
{
    if (bitDepth != 16 && bitDepth != 24 && bitDepth != 32)
        throw std::runtime_error("writeWav: bitDepth must be 16, 24 or 32");
    if (buffer.channels < 1 || buffer.data.size() != static_cast<size_t>(buffer.channels))
        throw std::runtime_error("writeWav: inconsistent channel layout");
    const size_t frames = buffer.frames();
    for (const auto& ch : buffer.data)
        if (ch.size() != frames)
            throw std::runtime_error("writeWav: channels differ in length");

    drwav_data_format fmt{};
    fmt.container = drwav_container_riff;
    fmt.format = bitDepth == 32 ? DR_WAVE_FORMAT_IEEE_FLOAT : DR_WAVE_FORMAT_PCM;
    fmt.channels = static_cast<drwav_uint32>(buffer.channels);
    fmt.sampleRate = static_cast<drwav_uint32>(buffer.sampleRate + 0.5);
    fmt.bitsPerSample = static_cast<drwav_uint32>(bitDepth);

    drwav wav;
    if (!drwav_init_file_write(&wav, path.c_str(), &fmt, nullptr))
        throw std::runtime_error("writeWav: cannot create " + path);
    struct Closer
    {
        drwav* w;
        ~Closer() { drwav_uninit(w); }
    } closer{&wav};

    std::vector<float> interleaved(frames * static_cast<size_t>(buffer.channels));
    for (size_t i = 0; i < frames; ++i)
        for (int c = 0; c < buffer.channels; ++c)
            interleaved[i * static_cast<size_t>(buffer.channels) + static_cast<size_t>(c)] = buffer.data[static_cast<size_t>(c)][i];

    drwav_uint64 written = 0;
    if (bitDepth == 32)
    {
        written = drwav_write_pcm_frames(&wav, frames, interleaved.data());
    }
    else
    {
        const size_t n = interleaved.size();
        if (bitDepth == 16)
        {
            std::vector<drwav_int16> tmp(n);
            drwav_f32_to_s16(tmp.data(), interleaved.data(), n);
            written = drwav_write_pcm_frames(&wav, frames, tmp.data());
        }
        else
        {
            // 24-bit: scale by 2^23, round, clamp, pack little-endian.
            std::vector<uint8_t> tmp(n * 3);
            for (size_t i = 0; i < n; ++i)
            {
                double v = static_cast<double>(interleaved[i]) * 8388608.0;
                v = v < -8388608.0 ? -8388608.0 : (v > 8388607.0 ? 8388607.0 : v);
                const int32_t s = static_cast<int32_t>(v < 0 ? v - 0.5 : v + 0.5);
                tmp[i * 3 + 0] = static_cast<uint8_t>(s & 0xFF);
                tmp[i * 3 + 1] = static_cast<uint8_t>((s >> 8) & 0xFF);
                tmp[i * 3 + 2] = static_cast<uint8_t>((s >> 16) & 0xFF);
            }
            written = drwav_write_pcm_frames(&wav, frames, tmp.data());
        }
    }
    if (written != frames)
        throw std::runtime_error("writeWav: short write to " + path);
}
} // namespace hvda
