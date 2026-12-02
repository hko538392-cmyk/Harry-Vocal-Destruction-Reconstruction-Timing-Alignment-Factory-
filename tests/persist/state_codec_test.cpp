#include <hvda/persist/StateCodec.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <random>

using namespace hvda;

namespace
{
EditOp mkOp(OpType t, int64_t a, int64_t b, std::vector<uint8_t> payload)
{
    return {0, t, {a, b}, std::move(payload)};
}

SessionState sample()
{
    SessionState s;
    s.schemaVersion = kSchemaVersion;
    s.revision = 42;
    for (int i = 0; i < 16; ++i)
        s.sessionKey[i] = static_cast<uint8_t>(0xA0 + i);

    ModificationState m;
    m.modPersistentId = "mod-1";
    m.sourcePersistentId = "src-\xC3\xA9"; // non-ASCII bytes survive
    m.sharedGroupId = "grp-1";
    NoteEdit e;
    e.anchor = {100, 2000};
    e.pitchCents = -37.5f;
    e.drift = 0.25f;
    e.formantSemis = 1.5f;
    e.timeOffset = -12;
    m.edits.append(mkOp(OpType::SetNote, 100, 2000, encodeSetNote(e)));
    m.edits.append(mkOp(OpType::SplitNote, 5, 9, {1, 2, 3}));
    m.edits.append(mkOp(OpType::SetTransition, 0, 0, {}));
    m.edits.undo(); // leaves one op on the redo stack
    ModificationState m2 = m;
    m2.modPersistentId = "mod-2";
    s.modifications = {m, m2};

    std::array<uint8_t, 32> h{};
    for (int i = 0; i < 32; ++i)
        h[i] = static_cast<uint8_t>(i * 7);
    s.sourceHashes = {{"src-1", h}, {"", {}}};
    s.sessionBlob = {9, 8, 7, 0, 255};
    return s;
}

void requireEqual(const SessionState& a, const SessionState& b)
{
    REQUIRE(a.schemaVersion == b.schemaVersion);
    REQUIRE(a.revision == b.revision);
    REQUIRE(a.sessionKey == b.sessionKey);
    REQUIRE(a.sourceHashes == b.sourceHashes);
    REQUIRE(a.sessionBlob == b.sessionBlob);
    REQUIRE(a.modifications.size() == b.modifications.size());
    for (size_t i = 0; i < a.modifications.size(); ++i)
    {
        const auto &x = a.modifications[i], &y = b.modifications[i];
        REQUIRE(x.modPersistentId == y.modPersistentId);
        REQUIRE(x.sourcePersistentId == y.sourcePersistentId);
        REQUIRE(x.sharedGroupId == y.sharedGroupId);
        REQUIRE(x.edits.revision() == y.edits.revision());
        REQUIRE(x.edits.lastSeq() == y.edits.lastSeq());
        auto same = [](const std::vector<EditOp>& p, const std::vector<EditOp>& q) {
            REQUIRE(p.size() == q.size());
            for (size_t k = 0; k < p.size(); ++k)
            {
                REQUIRE(p[k].seq == q[k].seq);
                REQUIRE(p[k].type == q[k].type);
                REQUIRE(p[k].range == q[k].range);
                REQUIRE(p[k].payload == q[k].payload);
            }
        };
        same(x.edits.ops(), y.edits.ops());
        same(x.edits.redoOps(), y.edits.redoOps());
    }
}

void put64(std::vector<uint8_t>& v, size_t at, uint64_t x)
{
    for (int i = 0; i < 8; ++i)
        v[at + i] = static_cast<uint8_t>(x >> (8 * i));
}
void reseal(std::vector<uint8_t>& v) // recompute the trailer so only the parser's own checks stand guard
{
    if (v.size() < 8)
        return;
    put64(v, v.size() - 8, xxh64(v.data(), v.size() - 8));
}
} // namespace

TEST_CASE("xxh64_known_vectors")
{
    REQUIRE(xxh64(nullptr, 0, 0) == 0xEF46DB3751D8E999ULL);
    const uint8_t abc[] = {'a', 'b', 'c'};
    REQUIRE(xxh64(abc, 3, 0) == 0x44BC2CF5AD770999ULL);
    // Longer inputs exercise the 32-byte stripe loop, 8/4/1-byte tails and the seed; values from an
    // independent implementation of the public spec.
    std::vector<uint8_t> d(100);
    for (size_t i = 0; i < d.size(); ++i)
        d[i] = static_cast<uint8_t>(i);
    REQUIRE(xxh64(d.data(), 13, 0) == 0x13d17c4c779723a8ULL);
    REQUIRE(xxh64(d.data(), 32, 0) == 0xcbf59c5116ff32b4ULL);
    REQUIRE(xxh64(d.data(), 40, 0) == 0xf5da40f1b11741e9ULL);
    REQUIRE(xxh64(d.data(), 100, 0) == 0x6ac1e58032166597ULL);
    REQUIRE(xxh64(d.data(), 100, 1) == 0x3d19a3a2098a7023ULL);
}

TEST_CASE("codec_roundtrip")
{
    const SessionState s = sample();
    const auto bytes = encode(s);
    REQUIRE(std::memcmp(bytes.data(), "HVDA", 4) == 0);
    const auto r = decode(bytes);
    REQUIRE(r.status == DecodeStatus::Ok);
    REQUIRE(r.state.has_value());
    requireEqual(*r.state, s);

    // The restored EditList behaves like the original: redo works, seq is never reused.
    EditList l = r.state->modifications[0].edits;
    REQUIRE(l.redo());
    REQUIRE(l.ops().size() == 3);
    EditList l2 = r.state->modifications[0].edits;
    REQUIRE(l2.append(mkOp(OpType::SetNote, 1, 2, {})) == s.modifications[0].edits.lastSeq() + 1);

    // Empty state also round-trips.
    SessionState e;
    e.schemaVersion = kSchemaVersion;
    const auto re = decode(encode(e));
    REQUIRE(re.status == DecodeStatus::Ok);
    requireEqual(*re.state, e);
}

TEST_CASE("codec_checksum_mismatch_detected")
{
    const auto good = encode(sample());
    for (size_t i = 16; i < good.size(); i += 5) // payload and trailer bytes (header fields have their own statuses)
    {
        auto bad = good;
        bad[i] ^= 0x10;
        const auto r = decode(bad);
        REQUIRE(r.status == DecodeStatus::ChecksumMismatch);
        REQUIRE_FALSE(r.state.has_value());
    }
}

TEST_CASE("codec_truncated_every_prefix")
{
    const auto good = encode(sample());
    for (size_t n = 0; n < good.size(); ++n)
    {
        const auto r = decode(good.data(), n);
        REQUIRE(r.status == DecodeStatus::Truncated);
        REQUIRE_FALSE(r.state.has_value());
    }
    // Huge declared length with a tiny buffer: failure, no allocation.
    auto huge = good;
    put64(huge, 8, 0xFFFFFFFFFFFFFFF0ULL);
    REQUIRE(decode(huge).status == DecodeStatus::Truncated);
}

TEST_CASE("codec_future_version_refused")
{
    auto v = encode(sample());
    v[4] = static_cast<uint8_t>(kSchemaVersion + 1);
    reseal(v);
    const auto r = decode(v);
    REQUIRE(r.status == DecodeStatus::FutureVersion);
    REQUIRE_FALSE(r.state.has_value());
}

TEST_CASE("codec_malformed_content_rejected_cleanly")
{
    // Valid checksum, absurd internal counts / lengths.
    auto v = encode(sample());
    // modCount lives right after revision(8) + key(16) in the payload.
    const size_t modCountAt = 16 + 8 + 16;
    for (uint32_t c : {0xFFFFFFFFu, 0x7FFFFFFFu, 1000000u})
    {
        auto b = v;
        for (int i = 0; i < 4; ++i)
            b[modCountAt + i] = static_cast<uint8_t>(c >> (8 * i));
        reseal(b);
        REQUIRE(decode(b).status == DecodeStatus::Malformed);
    }
    auto bm = v;
    bm[0] = 'X';
    reseal(bm);
    REQUIRE(decode(bm).status == DecodeStatus::Malformed);
}

TEST_CASE("codec_v0_migrates")
{
    // Hand-built schema-0 container (layout documented in StateCodec.h): one modification, one live op,
    // one redo op, a 2-byte session blob. No revision, sessionKey or sourceHashes.
    std::vector<uint8_t> p;
    auto u8 = [&](uint8_t x) { p.push_back(x); };
    auto u32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) u8(static_cast<uint8_t>(x >> (8 * i))); };
    auto u64 = [&](uint64_t x) { for (int i = 0; i < 8; ++i) u8(static_cast<uint8_t>(x >> (8 * i))); };
    auto str = [&](const char* s) { u32(static_cast<uint32_t>(std::strlen(s))); for (; *s; ++s) u8(static_cast<uint8_t>(*s)); };
    u32(1);                 // modCount
    str("m0"); str("s0"); str("g0");
    u64(5);                 // lastSeq
    u32(1);                 // live ops
    u64(3); u8(0); u64(10); u64(20); u32(2); u8(1); u8(0xEE); // seq 3, SetNote, [10,20), payload {1,0xEE}
    u32(1);                 // redo ops
    u64(5); u8(1); u64(30); u64(40); u32(0);                  // seq 5, SplitNote, [30,40), no payload
    u32(2); u8(0xBE); u8(0xEF);                               // blob

    std::vector<uint8_t> f = {'H', 'V', 'D', 'A', 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i)
        f.push_back(static_cast<uint8_t>(p.size() >> (8 * i)));
    f.insert(f.end(), p.begin(), p.end());
    f.resize(f.size() + 8);
    reseal(f);

    const auto r = decode(f);
    REQUIRE(r.status == DecodeStatus::Migrated);
    REQUIRE(r.state.has_value());
    const auto& s = *r.state;
    REQUIRE(s.schemaVersion == kSchemaVersion);
    REQUIRE(s.modifications.size() == 1);
    const auto& m = s.modifications[0];
    REQUIRE(m.modPersistentId == "m0");
    REQUIRE(m.sourcePersistentId == "s0");
    REQUIRE(m.sharedGroupId == "g0");
    REQUIRE(m.edits.ops().size() == 1);
    REQUIRE(m.edits.ops()[0].seq == 3);
    REQUIRE(m.edits.ops()[0].range == SampleRange{10, 20});
    REQUIRE(m.edits.ops()[0].payload == std::vector<uint8_t>{1, 0xEE});
    REQUIRE(m.edits.redoOps().size() == 1);
    REQUIRE(m.edits.redoOps()[0].type == OpType::SplitNote);
    REQUIRE(m.edits.lastSeq() == 5);
    REQUIRE(m.edits.revision() == 2);   // ops + redo
    REQUIRE(s.revision == 3);           // modCount + per-list revisions
    REQUIRE(s.sourceHashes.empty());
    REQUIRE(s.sessionBlob == std::vector<uint8_t>{0xBE, 0xEF});
    // Deterministic derived key; differs per payload and is not all zero.
    const auto again = decode(f);
    REQUIRE(again.state->sessionKey == s.sessionKey);
    REQUIRE(s.sessionKey != std::array<uint8_t, 16>{});
    // Re-encoding the migrated state yields a current-schema blob that decodes Ok and identically.
    const auto up = decode(encode(s));
    REQUIRE(up.status == DecodeStatus::Ok);
    requireEqual(*up.state, s);
}

TEST_CASE("codec_fuzz_10k")
{
    const SessionState orig = sample();
    const auto good = encode(orig);
    std::mt19937_64 rng(0x48564441u);
    auto pick = [&](size_t n) { return static_cast<size_t>(rng() % n); };

    auto mutate = [&](std::vector<uint8_t> v) {
        switch (pick(4))
        {
        case 0: // bit flips
            for (size_t k = 0, n = 1 + pick(4); k < n && !v.empty(); ++k)
                v[pick(v.size())] ^= static_cast<uint8_t>(1u << pick(8));
            break;
        case 1: // truncation
            v.resize(pick(v.size() + 1));
            break;
        case 2: // insertion
        {
            const size_t at = pick(v.size() + 1);
            std::vector<uint8_t> ins(1 + pick(16));
            for (auto& b : ins) b = static_cast<uint8_t>(rng());
            v.insert(v.begin() + static_cast<std::ptrdiff_t>(at), ins.begin(), ins.end());
            break;
        }
        default: // byte overwrite, biased to 0x00/0xFF so lengths become extreme
            for (size_t k = 0, n = 1 + pick(3); k < n && !v.empty(); ++k)
                v[pick(v.size())] = pick(2) ? 0xFF : static_cast<uint8_t>(rng());
        }
        return v;
    };

    int resealedOk = 0, resealedFail = 0;
    for (int i = 0; i < 10000; ++i)
    {
        auto m = mutate(good);
        if (i % 2 == 1) // re-sealed arm: valid container checksum, corrupt payload, exercises the parser's bounds checks
        {
            if (m.size() >= 24)
            {
                // Keep the declared length consistent with the mutated size so the parser reaches the payload.
                put64(m, 8, m.size() - 24);
                m[4] = static_cast<uint8_t>(kSchemaVersion); // mutation of the schema field is covered by the other arm
                m[5] = m[6] = m[7] = 0;
                std::memcpy(m.data(), "HVDA", 4);
            }
            reseal(m);
        }
        const auto r = decode(m);
        if (r.status == DecodeStatus::Ok || r.status == DecodeStatus::Migrated)
        {
            REQUIRE(r.state.has_value());
            if (i % 2 == 0)
            {
                // Unsealed corruption must never be accepted with different content.
                REQUIRE(r.status == DecodeStatus::Ok);
                REQUIRE(encode(*r.state) == good);
            }
            else
            {
                // Well-formed: it must re-encode and decode back to itself.
                const auto again = decode(encode(*r.state));
                REQUIRE(again.status == DecodeStatus::Ok);
                REQUIRE(encode(*again.state) == encode(*r.state));
                ++resealedOk;
            }
        }
        else
        {
            REQUIRE_FALSE(r.state.has_value());
            if (i % 2 == 1)
                ++resealedFail;
        }
    }
    REQUIRE(resealedFail > 0);
    (void)resealedOk;
}
