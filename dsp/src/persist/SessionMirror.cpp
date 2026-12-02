#include <hvda/persist/SessionMirror.h>

#include <hvda/persist/StateCodec.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <pwd.h>
#include <unistd.h>

namespace hvda
{
namespace
{
constexpr uint8_t kMagic[4] = {'H', 'V', 'M', 'R'};
constexpr size_t kEnvHeader = 4 + 8 + 8;
void put64(std::vector<uint8_t>& b, uint64_t v)
{
    for (int i = 0; i < 8; ++i)
        b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
uint64_t get64(const uint8_t* p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}
bool valid(const DecodeResult& r) { return (r.status == DecodeStatus::Ok || r.status == DecodeStatus::Migrated) && r.state; }
} // namespace

std::vector<uint8_t> encodeGeneration(uint64_t seq, const SessionState& state)
{
    const auto codec = encode(state);
    std::vector<uint8_t> b(kMagic, kMagic + 4);
    put64(b, seq);
    put64(b, codec.size());
    b.insert(b.end(), codec.begin(), codec.end());
    put64(b, xxh64(b.data(), b.size()));
    return b;
}

std::optional<MirrorGeneration> decodeGeneration(const std::vector<uint8_t>& b)
{
    if (b.size() < kEnvHeader + 8 || std::memcmp(b.data(), kMagic, 4) != 0)
        return std::nullopt;
    const uint64_t len = get64(b.data() + 12);
    if (len != b.size() - kEnvHeader - 8)
        return std::nullopt;
    if (xxh64(b.data(), b.size() - 8) != get64(b.data() + b.size() - 8))
        return std::nullopt;
    MirrorGeneration g;
    g.seq = get64(b.data() + 4);
    g.result = decode(b.data() + kEnvHeader, static_cast<size_t>(len));
    return g;
}

std::array<uint8_t, 16> sessionKeyFor(const std::vector<std::pair<std::string, std::array<uint8_t, 32>>>& sourceHashes)
{
    auto sorted = sourceHashes;
    std::sort(sorted.begin(), sorted.end());
    std::vector<uint8_t> buf;
    for (const auto& s : sorted)
    {
        const uint32_t n = static_cast<uint32_t>(s.first.size());
        for (int i = 0; i < 4; ++i)
            buf.push_back(static_cast<uint8_t>(n >> (8 * i)));
        buf.insert(buf.end(), s.first.begin(), s.first.end());
        buf.insert(buf.end(), s.second.begin(), s.second.end());
    }
    // Seeds differ from the codec's schema-0 migration key (0 and 1), so the two derivations never coincide.
    const uint64_t a = xxh64(buf.data(), buf.size(), 0x48564441'4B455931ull);
    const uint64_t b = xxh64(buf.data(), buf.size(), 0x48564441'4B455932ull);
    std::array<uint8_t, 16> key{};
    for (int i = 0; i < 8; ++i)
    {
        key[i] = static_cast<uint8_t>(a >> (8 * i));
        key[8 + i] = static_cast<uint8_t>(b >> (8 * i));
    }
    return key;
}

std::string sessionKeyHex(const std::array<uint8_t, 16>& key)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (uint8_t b : key)
    {
        s += d[b >> 4];
        s += d[b & 15];
    }
    return s;
}

std::filesystem::path defaultSessionsRoot()
{
    const char* home = std::getenv("HOME");
    if (!home || !*home)
    {
        const passwd* pw = ::getpwuid(::getuid());
        home = pw ? pw->pw_dir : "/";
    }
    return std::filesystem::path(home) / "Library" / "Application Support" / "HVDA" / "Sessions";
}

SessionMirror::SessionMirror(std::filesystem::path root, FileSystem& fs, const Clock& clock, std::chrono::milliseconds debounce)
    : root_(std::move(root)), fs_(fs), clock_(clock), debounce_(debounce)
{
}

std::filesystem::path SessionMirror::dirFor(const std::array<uint8_t, 16>& key) const { return root_ / sessionKeyHex(key); }

std::filesystem::path SessionMirror::slotPath(const std::array<uint8_t, 16>& key, int slot) const
{
    return dirFor(key) / ("gen" + std::to_string(slot) + ".hvda");
}

SessionMirror::Slots SessionMirror::scan(const std::array<uint8_t, 16>& key) const
{
    Slots s;
    uint64_t maxSeq = 0;
    for (int i = 0; i < kGenerations; ++i)
    {
        auto bytes = fs_.read(slotPath(key, i));
        if (!bytes)
            continue;
        auto g = decodeGeneration(*bytes);
        if (g && valid(g->result))
        {
            s.seq[i] = g->seq;
            maxSeq = std::max(maxSeq, g->seq);
        }
    }
    s.nextSeq = maxSeq + 1;
    return s;
}

void SessionMirror::noteChanged(const SessionState& state)
{
    auto copy = std::make_shared<const SessionState>(state); // copy outside the lock
    const auto now = clock_.now();
    std::lock_guard<std::mutex> lk(mu_);
    if (!pending_)
        firstUnwritten_ = now;
    pending_ = std::move(copy);
    ++changeSeq_;
    lastChange_ = now;
}

bool SessionMirror::writePending(SyncMode mode)
{
    std::lock_guard<std::mutex> io(io_);
    std::shared_ptr<const SessionState> snap;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        snap = pending_;
        gen = changeSeq_;
    }
    if (!snap)
        return true;
    const auto key = snap->sessionKey;
    std::filesystem::path tmp;
    try
    {
        auto it = slotCache_.find(key);
        if (it == slotCache_.end())
            it = slotCache_.emplace(key, scan(key)).first;
        Slots slots = it->second;
        slotCache_.erase(it); // invalidated until the write fully succeeds
        // Victim: an unreadable/missing slot first, otherwise the lowest seq (the oldest generation).
        int victim = 0;
        for (int i = 0; i < kGenerations; ++i)
        {
            if (!slots.seq[i]) { victim = i; break; }
            if (*slots.seq[i] < *slots.seq[victim]) victim = i;
        }
        const auto target = slotPath(key, victim);
        tmp = target;
        tmp += ".tmp";
        const uint64_t seq = slots.nextSeq;
        const auto bytes = encodeGeneration(seq, *snap);
        fs_.writeFile(tmp, bytes);
        fs_.fsyncFile(tmp, mode);
        fs_.rename(tmp, target);
        fs_.fsyncDir(dirFor(key), mode);
        slots.seq[victim] = seq;
        slots.nextSeq = seq + 1;
        slotCache_[key] = slots;
        std::lock_guard<std::mutex> lk(mu_);
        if (changeSeq_ == gen)
            pending_.reset();
        backoff_ = std::chrono::milliseconds(0);
        nextAttempt_ = {};
        return true;
    }
    catch (const std::exception&)
    {
        slotCache_.erase(key);
        if (!tmp.empty())
            fs_.remove(tmp);
        const auto now = clock_.now();
        std::lock_guard<std::mutex> lk(mu_);
        ++failures_;
        backoff_ = backoff_.count() == 0 ? std::chrono::milliseconds(250) : std::min(backoff_ * 2, std::chrono::milliseconds(5000));
        nextAttempt_ = now + backoff_;
        return false; // stays pending; tick() retries after the backoff
    }
}

void SessionMirror::flushNow() { writePending(SyncMode::Full); }

void SessionMirror::tick()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!pending_)
            return;
        const auto now = clock_.now();
        if (now < nextAttempt_)
            return;
        if (!(now - lastChange_ >= debounce_ || now - firstUnwritten_ >= debounce_ * 10))
            return;
    }
    writePending(SyncMode::Fast);
}

std::optional<SessionState> SessionMirror::recoverIo(const std::array<uint8_t, 16>& key) const
{
    std::optional<SessionState> best;
    uint64_t bestSeq = 0;
    for (int i = 0; i < kGenerations; ++i)
    {
        auto bytes = fs_.read(slotPath(key, i));
        if (!bytes)
            continue;
        auto g = decodeGeneration(*bytes);
        if (g && valid(g->result) && (!best || g->seq > bestSeq))
        {
            bestSeq = g->seq;
            best = std::move(g->result.state);
        }
    }
    return best;
}

std::optional<SessionState> SessionMirror::recover(std::array<uint8_t, 16> key) const
{
    std::lock_guard<std::mutex> io(io_);
    return recoverIo(key);
}

std::optional<uint64_t> SessionMirror::latestRevision(std::array<uint8_t, 16> key) const
{
    auto s = recover(key);
    if (!s)
        return std::nullopt;
    return s->revision;
}

bool SessionMirror::hasPending() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return pending_ != nullptr;
}

uint64_t SessionMirror::failureCount() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return failures_;
}
} // namespace hvda
