#pragma once

#include <hvda/model/DocumentModel.h>

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hvda
{
/// Plain-data snapshot of a document (what the persistence codec reads and writes). DocumentModel fills
/// schemaVersion, revision and modifications; sessionKey, sourceHashes and sessionBlob belong to the
/// host adapter / codec and are left default by DocumentModel::snapshot().
struct SessionState
{
    uint32_t schemaVersion = 0;
    uint64_t revision = 0;
    std::array<uint8_t, 16> sessionKey{};
    std::vector<ModificationState> modifications;
    std::vector<std::pair<std::string, std::array<uint8_t, 32>>> sourceHashes;
    std::vector<uint8_t> sessionBlob;
};
} // namespace hvda
