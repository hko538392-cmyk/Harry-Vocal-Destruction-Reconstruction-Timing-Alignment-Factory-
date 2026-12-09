#pragma once

#include <hvda/io/Wav.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace hvda::plugin
{
/// Time-aligned audio of one follower vocal, built offline and played by the audio thread in place of the
/// ordinary render wherever it is valid (CaptureEngine::overlayAligned). Immutable once published.
struct AlignedLayer
{
    struct Piece
    {
        int64_t start = 0, end = 0;                ///< capture samples [start, end)
        std::vector<std::vector<float>> data;      ///< channels x (end - start)
    };
    /// The analysed buffer the layer was built from. The layer plays only while the core still plays
    /// from this very buffer (the shared_ptr keeps the identity unique).
    std::shared_ptr<const AudioBuffer> sourceKey;
    uint64_t editGeneration = 0; ///< ControllerCore::editGeneration() at build time
    std::vector<Piece> pieces;   ///< sorted, disjoint
};
} // namespace hvda::plugin
