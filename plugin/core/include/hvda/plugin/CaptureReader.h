#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Read-only access to ANOTHER instance's capture.wav (vocal sync). Opens O_RDONLY, takes no lock (the
// writer holds an exclusive flock, which does not stop a plain read), and never writes. The WAV header is
// valid at every moment (CaptureStore rewrites the sizes whenever the file grows), and the data length is
// clamped to the file size, so a capture that is still growing, short or half-written gives a short read
// or an error string, never a crash. Framework-free (POSIX).

namespace hvda::plugin
{
struct CaptureRead
{
    bool ok = false;
    std::string error;       ///< why not (readable)
    double sampleRate = 0.0;
    int channels = 0;
    int64_t fileFrames = 0;  ///< frames present in the file when it was read
};

/// Mono mix (equal-weight average of the channels) of capture frames [start, start + n) into `out`
/// (resized to n; frames beyond the end of the file are zero). `path` must be an absolute path whose
/// file name is capture.wav. At most 1 << 27 frames per call.
CaptureRead readCaptureMono(const std::filesystem::path& path, int64_t start, int64_t n, std::vector<float>& out);
} // namespace hvda::plugin
