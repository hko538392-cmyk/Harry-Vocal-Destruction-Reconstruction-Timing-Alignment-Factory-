#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace hvda
{
/// Planar float audio. `data[channel][frame]`; all channels have equal length.
struct AudioBuffer
{
    double sampleRate = 48000.0;
    int channels = 1;
    std::vector<std::vector<float>> data;

    size_t frames() const { return data.empty() ? 0 : data[0].size(); }
};

/// Reads a WAV file (PCM 8/16/24/32 or float) into floats. Throws std::runtime_error on failure.
AudioBuffer readWav(const std::string& path);

/// Writes a WAV file. bitDepth: 16, 24 (PCM) or 32 (IEEE float). Throws std::runtime_error on failure.
void writeWav(const std::string& path, const AudioBuffer& buffer, int bitDepth = 24);
} // namespace hvda
