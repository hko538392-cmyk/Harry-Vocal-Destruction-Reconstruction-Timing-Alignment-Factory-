#include <hvda/persist/StateCodec.h>

#include <algorithm>
#include <cstring>
#include <new>

namespace hvda
{
namespace
{
// ---- XXH64 -------------------------------------------------------------------------------------
constexpr uint64_t P1 = 11400714785074694791ULL, P2 = 14029467366897019727ULL, P3 = 1609587929392839161ULL,
                   P4 = 9650029242287828579ULL, P5 = 2870177450012600261ULL;
inline uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
inline uint64_t rd64(const uint8_t* p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}
inline uint32_t rd32(const uint8_t* p)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i)
        v |= static_cast<uint32_t>(p[i]) << (8 * i);
    return v;
}
inline uint64_t round1(uint64_t acc, uint64_t in) { return rotl(acc + in * P2, 31) * P1; }
inline uint64_t mergeRound(uint64_t acc, uint64_t v) { return (acc ^ round1(0, v)) * P1 + P4; }

// ---- writer ------------------------------------------------------------------------------------
struct Writer
{
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u32(uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); }
    void u64(uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); }
    void i64(int64_t v) { u64(static_cast<uint64_t>(v)); }
    void bytes(const uint8_t* p, std::size_t n) { b.insert(b.end(), p, p + n); }
    void vec(const std::vector<uint8_t>& v) { u32(static_cast<uint32_t>(v.size())); bytes(v.data(), v.size()); }
    void str(const std::string& s) { u32(static_cast<uint32_t>(s.size())); bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }
};

void writeOps(Writer& w, const std::vector<EditOp>& ops)
{
    w.u32(static_cast<uint32_t>(ops.size()));
    for (const auto& o : ops)
    {
        w.u64(o.seq);
        w.u8(static_cast<uint8_t>(o.type));
        w.i64(o.range.start);
        w.i64(o.range.end);
        w.vec(o.payload);
    }
}

// ---- reader (every length is checked against the remaining bytes before any allocation) --------
struct Reader
{
    const uint8_t* p;
    std::size_t n;
    bool ok = true;
    std::size_t left() const { return n; }
    bool need(std::size_t k)
    {
        if (!ok || k > n)
            return ok = false;
        return true;
    }
    uint8_t u8() { if (!need(1)) return 0; uint8_t v = *p; ++p; --n; return v; }
    uint32_t u32() { if (!need(4)) return 0; uint32_t v = rd32(p); p += 4; n -= 4; return v; }
    uint64_t u64() { if (!need(8)) return 0; uint64_t v = rd64(p); p += 8; n -= 8; return v; }
    int64_t i64() { return static_cast<int64_t>(u64()); }
    void bytes(uint8_t* dst, std::size_t k) { if (!need(k)) return; if (k) std::memcpy(dst, p, k); p += k; n -= k; }
    std::vector<uint8_t> vec()
    {
        const uint32_t len = u32();
        std::vector<uint8_t> v;
        if (!need(len)) return v;
        v.assign(p, p + len);
        p += len; n -= len;
        return v;
    }
    std::string str()
    {
        const uint32_t len = u32();
        std::string s;
        if (!need(len)) return s;
        s.assign(reinterpret_cast<const char*>(p), len);
        p += len; n -= len;
        return s;
    }
    /// Reads an element count; an element takes at least `minBytes`, so a count that cannot fit is a failure.
    uint32_t count(std::size_t minBytes)
    {
        const uint32_t c = u32();
        if (ok && static_cast<uint64_t>(c) * minBytes > n)
            ok = false;
        return ok ? c : 0;
    }
};

std::vector<EditOp> readOps(Reader& r)
{
    std::vector<EditOp> ops;
    const uint32_t c = r.count(8 + 1 + 8 + 8 + 4);
    for (uint32_t i = 0; i < c && r.ok; ++i)
    {
        EditOp o;
        o.seq = r.u64();
        const uint8_t t = r.u8();
        if (t > static_cast<uint8_t>(OpType::AlignOffset))
        {
            r.ok = false;
            break;
        }
        o.type = static_cast<OpType>(t);
        o.range.start = r.i64();
        o.range.end = r.i64();
        o.payload = r.vec();
        ops.push_back(std::move(o));
    }
    return ops;
}

constexpr std::size_t kHeader = 4 + 4 + 8, kTrailer = 8;
constexpr uint8_t kMagic[4] = {'H', 'V', 'D', 'A'};

std::vector<uint8_t> seal(uint32_t schema, const std::vector<uint8_t>& payload)
{
    Writer w;
    w.bytes(kMagic, 4);
    w.u32(schema);
    w.u64(payload.size());
    w.bytes(payload.data(), payload.size());
    w.u64(xxh64(w.b.data(), w.b.size()));
    return std::move(w.b);
}

bool readMod(Reader& r, ModificationState& m, bool v1)
{
    m.modPersistentId = r.str();
    m.sourcePersistentId = r.str();
    m.sharedGroupId = r.str();
    const uint64_t lastSeq = r.u64();
    uint64_t rev = 0;
    if (v1)
        rev = r.u64();
    auto ops = readOps(r);
    auto redo = readOps(r);
    if (!r.ok)
        return false;
    if (!v1)
        rev = ops.size() + redo.size();
    m.edits = EditList::fromParts(std::move(ops), std::move(redo), lastSeq, rev);
    return true;
}

bool parsePayload(const uint8_t* p, std::size_t n, uint32_t schema, SessionState& s)
{
    Reader r{p, n};
    const bool v1 = schema == 1;
    s.schemaVersion = kSchemaVersion;
    if (v1)
    {
        s.revision = r.u64();
        r.bytes(s.sessionKey.data(), 16);
    }
    const uint32_t mods = r.count(4 + 4 + 4 + 8 + (v1 ? 8 : 0) + 4 + 4);
    for (uint32_t i = 0; i < mods && r.ok; ++i)
    {
        ModificationState m;
        if (!readMod(r, m, v1))
            return false;
        s.modifications.push_back(std::move(m));
    }
    if (v1)
    {
        const uint32_t srcs = r.count(4 + 32);
        for (uint32_t i = 0; i < srcs && r.ok; ++i)
        {
            std::pair<std::string, std::array<uint8_t, 32>> e;
            e.first = r.str();
            r.bytes(e.second.data(), 32);
            s.sourceHashes.push_back(std::move(e));
        }
    }
    s.sessionBlob = r.vec();
    if (!r.ok || r.left() != 0)
        return false;
    if (!v1)
    {
        uint64_t rev = s.modifications.size();
        for (const auto& m : s.modifications)
            rev += m.edits.revision();
        s.revision = rev;
        const uint64_t a = xxh64(p, n, 0), b = xxh64(p, n, 1);
        for (int i = 0; i < 8; ++i)
        {
            s.sessionKey[i] = static_cast<uint8_t>(a >> (8 * i));
            s.sessionKey[8 + i] = static_cast<uint8_t>(b >> (8 * i));
        }
    }
    return true;
}
} // namespace

uint64_t xxh64(const uint8_t* p, std::size_t len, uint64_t seed) noexcept
{
    if (len == 0)
        p = reinterpret_cast<const uint8_t*>(""); // avoid null arithmetic (UB) for an empty input
    const uint8_t* const end = p + len;
    uint64_t h;
    if (len >= 32)
    {
        uint64_t v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1;
        const uint8_t* const limit = end - 32;
        do
        {
            v1 = round1(v1, rd64(p));
            v2 = round1(v2, rd64(p + 8));
            v3 = round1(v3, rd64(p + 16));
            v4 = round1(v4, rd64(p + 24));
            p += 32;
        } while (p <= limit);
        h = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
        h = mergeRound(h, v1);
        h = mergeRound(h, v2);
        h = mergeRound(h, v3);
        h = mergeRound(h, v4);
    }
    else
        h = seed + P5;
    h += len;
    while (p + 8 <= end)
    {
        h ^= round1(0, rd64(p));
        h = rotl(h, 27) * P1 + P4;
        p += 8;
    }
    if (p + 4 <= end)
    {
        h ^= static_cast<uint64_t>(rd32(p)) * P1;
        h = rotl(h, 23) * P2 + P3;
        p += 4;
    }
    while (p < end)
    {
        h ^= static_cast<uint64_t>(*p++) * P5;
        h = rotl(h, 11) * P1;
    }
    h ^= h >> 33;
    h *= P2;
    h ^= h >> 29;
    h *= P3;
    h ^= h >> 32;
    return h;
}

std::vector<uint8_t> encode(const SessionState& s)
{
    Writer w;
    w.u64(s.revision);
    w.bytes(s.sessionKey.data(), 16);
    w.u32(static_cast<uint32_t>(s.modifications.size()));
    for (const auto& m : s.modifications)
    {
        w.str(m.modPersistentId);
        w.str(m.sourcePersistentId);
        w.str(m.sharedGroupId);
        w.u64(m.edits.lastSeq());
        w.u64(m.edits.revision());
        writeOps(w, m.edits.ops());
        writeOps(w, m.edits.redoOps());
    }
    w.u32(static_cast<uint32_t>(s.sourceHashes.size()));
    for (const auto& e : s.sourceHashes)
    {
        w.str(e.first);
        w.bytes(e.second.data(), 32);
    }
    w.vec(s.sessionBlob);
    return seal(kSchemaVersion, w.b);
}

DecodeResult decode(const uint8_t* data, std::size_t size) noexcept
{
    DecodeResult res;
    try
    {
        if (size < kHeader + kTrailer)
        {
            res.status = DecodeStatus::Truncated;
            return res;
        }
        if (std::memcmp(data, kMagic, 4) != 0)
        {
            res.status = DecodeStatus::Malformed;
            return res;
        }
        const uint32_t schema = rd32(data + 4);
        if (schema > kSchemaVersion)
        {
            res.status = DecodeStatus::FutureVersion;
            return res;
        }
        const uint64_t len = rd64(data + 8);
        if (len > size - kHeader - kTrailer)
        {
            res.status = DecodeStatus::Truncated;
            return res;
        }
        if (len < size - kHeader - kTrailer)
        {
            res.status = DecodeStatus::Malformed; // trailing bytes
            return res;
        }
        if (xxh64(data, kHeader + static_cast<std::size_t>(len)) != rd64(data + kHeader + len))
        {
            res.status = DecodeStatus::ChecksumMismatch;
            return res;
        }
        SessionState s;
        if (!parsePayload(data + kHeader, static_cast<std::size_t>(len), schema, s))
        {
            res.status = DecodeStatus::Malformed;
            return res;
        }
        res.status = schema == kSchemaVersion ? DecodeStatus::Ok : DecodeStatus::Migrated;
        res.state = std::move(s);
    }
    catch (const std::bad_alloc&)
    {
        res = DecodeResult{DecodeStatus::Malformed, std::nullopt};
    }
    catch (...)
    {
        res = DecodeResult{DecodeStatus::Malformed, std::nullopt};
    }
    return res;
}

DecodeResult decode(const std::vector<uint8_t>& bytes) noexcept { return decode(bytes.data(), bytes.size()); }
} // namespace hvda
