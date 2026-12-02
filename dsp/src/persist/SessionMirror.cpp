#include <hvda/persist/SessionMirror.h>

#include <hvda/persist/StateCodec.h>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <pwd.h>
#include <unistd.h>

namespace hvda
{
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
    Slots s{};
    for (int i = 0; i < kGenerations; ++i)
    {
        auto bytes = fs_.read(slotPath(key, i));
        if (!bytes)
            continue;
        auto r = decode(*bytes);
        if ((r.status == DecodeStatus::Ok || r.status == DecodeStatus::Migrated) && r.state)
            s[i] = r.state->revision;
    }
    return s;
}

void SessionMirror::noteChanged(const SessionState& state)
{
    std::lock_guard<std::mutex> lk(mu_);
    const auto now = clock_.now();
    if (!pending_)
        firstUnwritten_ = now;
    pending_ = state;
    lastChange_ = now;
}

bool SessionMirror::writeLocked()
{
    if (!pending_)
        return true;
    const auto key = pending_->sessionKey;
    try
    {
        auto it = slotCache_.find(key);
        if (it == slotCache_.end())
            it = slotCache_.emplace(key, scan(key)).first;
        Slots slots = it->second;
        // Victim: an unreadable/missing slot first, otherwise the lowest revision (the oldest generation).
        int victim = 0;
        for (int i = 0; i < kGenerations; ++i)
        {
            if (!slots[i]) { victim = i; break; }
            if (*slots[i] < *slots[victim]) victim = i;
        }
        const auto target = slotPath(key, victim);
        auto tmp = target;
        tmp += ".tmp";
        const auto bytes = encode(*pending_);
        const uint64_t rev = pending_->revision;
        slotCache_.erase(it); // invalidated until the write fully succeeds
        fs_.writeFile(tmp, bytes);
        fs_.fsyncFile(tmp);
        fs_.rename(tmp, target);
        fs_.fsyncDir(dirFor(key));
        slots[victim] = rev;
        slotCache_[key] = slots;
        pending_.reset();
        return true;
    }
    catch (const std::exception&)
    {
        ++failures_;
        slotCache_.erase(key);
        return false; // stays pending; the next tick retries
    }
}

void SessionMirror::flushNow()
{
    std::lock_guard<std::mutex> lk(mu_);
    writeLocked();
}

void SessionMirror::tick()
{
    std::lock_guard<std::mutex> lk(mu_);
    if (!pending_)
        return;
    const auto now = clock_.now();
    if (now - lastChange_ >= debounce_ || now - firstUnwritten_ >= debounce_ * 10)
        writeLocked();
}

std::optional<SessionState> SessionMirror::recoverLocked(const std::array<uint8_t, 16>& key, std::optional<uint64_t>* rev) const
{
    std::optional<SessionState> best;
    for (int i = 0; i < kGenerations; ++i)
    {
        auto bytes = fs_.read(slotPath(key, i));
        if (!bytes)
            continue;
        auto r = decode(*bytes);
        if ((r.status == DecodeStatus::Ok || r.status == DecodeStatus::Migrated) && r.state)
            if (!best || r.state->revision > best->revision)
                best = std::move(r.state);
    }
    if (best && rev)
        *rev = best->revision;
    return best;
}

std::optional<SessionState> SessionMirror::recover(std::array<uint8_t, 16> key) const
{
    std::lock_guard<std::mutex> lk(mu_);
    return recoverLocked(key, nullptr);
}

std::optional<uint64_t> SessionMirror::latestRevision(std::array<uint8_t, 16> key) const
{
    std::lock_guard<std::mutex> lk(mu_);
    std::optional<uint64_t> r;
    recoverLocked(key, &r);
    return r;
}

bool SessionMirror::hasPending() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return pending_.has_value();
}

uint64_t SessionMirror::failureCount() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return failures_;
}
} // namespace hvda
