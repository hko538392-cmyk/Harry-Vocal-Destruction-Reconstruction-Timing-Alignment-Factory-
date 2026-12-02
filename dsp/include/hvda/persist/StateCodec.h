#pragma once

#include <hvda/model/SessionState.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// Versioned, checksummed binary codec for SessionState (what the host stores in the project).
//
// Container (all integers little-endian):
//   "HVDA" (4) | schema u32 | payloadLength u64 | payload | xxHash64 u64
// The hash (seed 0) covers magic, schema, length and payload, i.e. every byte before the trailer.
//
// Payload, schema 1 (strings and vectors are u32 length-prefixed; floats are IEEE-754 bits via memcpy):
//   revision u64 | sessionKey 16 bytes | u32 modCount | modCount x Modification
//   | u32 sourceCount | sourceCount x (string path | 32 bytes hash) | u32 blobLen | blob bytes
//   Modification: string modPersistentId | string sourcePersistentId | string sharedGroupId | EditList
//   EditList:     u64 lastSeq | u64 revision | u32 opCount | ops | u32 redoCount | redo ops
//   Op:           u64 seq | u8 type | i64 range.start | i64 range.end | u32 payloadLen | payload bytes
// The EditList persists live ops, the redo stack, the next-seq counter and its revision, so a restored
// list behaves exactly like the original (undo/redo/append, seq never reused).
//
// Schema 0 (legacy, migrated on read): same container, payload =
//   u32 modCount | modCount x Modification0 | u32 blobLen | blob bytes
//   Modification0: three strings | u64 lastSeq | u32 opCount | ops | u32 redoCount | redo ops
// i.e. no state revision, no sessionKey, no sourceHashes and no per-list revision. Migration derives:
//   per-list revision = opCount + redoCount; state revision = modCount + sum of per-list revisions;
//   sessionKey = XXH64(payload, seed 0) as 8 LE bytes followed by XXH64(payload, seed 1) as 8 LE bytes;
//   sourceHashes empty; schemaVersion = kSchemaVersion.
//
// The analysis cache is never part of the blob (global constraint 15); sessionBlob is opaque.

namespace hvda
{
constexpr uint32_t kSchemaVersion = 1;

/// Ok: current schema, intact. Migrated: older schema, intact, upgraded in memory.
/// Malformed (addition to the brief's enum): the container is intact (checksum good) or has a bad magic,
/// but the content is not a valid state (bad magic, trailing bytes, invalid op type, bad counts).
enum class DecodeStatus
{
    Ok,
    Migrated,
    ChecksumMismatch,
    FutureVersion,
    Truncated,
    Malformed
};

struct DecodeResult
{
    DecodeStatus status = DecodeStatus::Truncated;
    std::optional<SessionState> state; ///< set only for Ok and Migrated
};

std::vector<uint8_t> encode(const SessionState& state);

/// Never throws and never reads outside [data, data + size). Replaces the brief's
/// `decode(std::span<const uint8_t>)`: the repo is C++17, which has no std::span.
DecodeResult decode(const uint8_t* data, std::size_t size) noexcept;
DecodeResult decode(const std::vector<uint8_t>& bytes) noexcept;

/// XXH64 (public algorithm spec), exposed for tests and tools.
uint64_t xxh64(const uint8_t* data, std::size_t size, uint64_t seed = 0) noexcept;
} // namespace hvda
