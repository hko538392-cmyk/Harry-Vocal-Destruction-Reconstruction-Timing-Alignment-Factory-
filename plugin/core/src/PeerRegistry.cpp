#include <hvda/plugin/PeerRegistry.h>

#include <hvda/plugin/CaptureStore.h> // realHomeDirectory

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <random>
#include <set>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hvda::plugin
{
namespace
{
// ---------------------------------------------------------------- the in-process list
struct Live
{
    std::mutex mu;
    std::vector<PeerRegistry*> all;
};
Live& live()
{
    static Live& l = *new Live; // intentionally leaked: survives static destruction (a registry may outlive main)
    return l;
}

// ---------------------------------------------------------------- a tiny JSON reader / writer
struct JV
{
    enum Type
    {
        Null,
        Bool,
        Num,
        Str,
        Arr,
        Obj
    } t = Null;
    double n = 0.0;
    bool b = false;
    std::string s;
    std::vector<JV> a;
    std::vector<std::pair<std::string, JV>> o;
    const JV* find(const char* k) const
    {
        for (const auto& kv : o)
            if (kv.first == k)
                return &kv.second;
        return nullptr;
    }
};

class JParser
{
public:
    explicit JParser(const std::string& s) : s_(s) {}
    bool parseDocument(JV& out)
    {
        if (!value(out, 0))
            return false;
        ws();
        return i_ == s_.size();
    }

private:
    void ws()
    {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r'))
            ++i_;
    }
    bool lit(const char* w)
    {
        const size_t n = std::strlen(w);
        if (s_.compare(i_, n, w) != 0)
            return false;
        i_ += n;
        return true;
    }
    static void utf8(std::string& o, unsigned c)
    {
        if (c < 0x80)
            o += static_cast<char>(c);
        else if (c < 0x800)
        {
            o += static_cast<char>(0xC0 | (c >> 6));
            o += static_cast<char>(0x80 | (c & 0x3F));
        }
        else
        {
            o += static_cast<char>(0xE0 | (c >> 12));
            o += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            o += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    bool str(std::string& out)
    {
        if (i_ >= s_.size() || s_[i_] != '"')
            return false;
        ++i_;
        while (i_ < s_.size())
        {
            const char c = s_[i_++];
            if (c == '"')
                return true;
            if (static_cast<unsigned char>(c) < 0x20)
                return false;
            if (c != '\\')
            {
                out += c;
                continue;
            }
            if (i_ >= s_.size())
                return false;
            const char e = s_[i_++];
            switch (e)
            {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u':
                {
                    if (i_ + 4 > s_.size())
                        return false;
                    unsigned v = 0;
                    for (int k = 0; k < 4; ++k)
                    {
                        const char h = s_[i_++];
                        v <<= 4;
                        if (h >= '0' && h <= '9')
                            v |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f')
                            v |= static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F')
                            v |= static_cast<unsigned>(h - 'A' + 10);
                        else
                            return false;
                    }
                    utf8(out, v);
                    break;
                }
                default: return false;
            }
        }
        return false; // unterminated
    }
    bool value(JV& v, int depth)
    {
        if (depth > 8)
            return false;
        ws();
        if (i_ >= s_.size())
            return false;
        const char c = s_[i_];
        if (c == '{')
        {
            ++i_;
            v.t = JV::Obj;
            ws();
            if (i_ < s_.size() && s_[i_] == '}')
            {
                ++i_;
                return true;
            }
            for (;;)
            {
                ws();
                std::string k;
                if (!str(k))
                    return false;
                ws();
                if (i_ >= s_.size() || s_[i_++] != ':')
                    return false;
                JV child;
                if (!value(child, depth + 1))
                    return false;
                v.o.emplace_back(std::move(k), std::move(child));
                if (v.o.size() > 64)
                    return false;
                ws();
                if (i_ >= s_.size())
                    return false;
                if (s_[i_] == ',')
                {
                    ++i_;
                    continue;
                }
                if (s_[i_] == '}')
                {
                    ++i_;
                    return true;
                }
                return false;
            }
        }
        if (c == '[')
        {
            ++i_;
            v.t = JV::Arr;
            ws();
            if (i_ < s_.size() && s_[i_] == ']')
            {
                ++i_;
                return true;
            }
            for (;;)
            {
                JV child;
                if (!value(child, depth + 1))
                    return false;
                v.a.push_back(std::move(child));
                if (v.a.size() > 8192)
                    return false;
                ws();
                if (i_ >= s_.size())
                    return false;
                if (s_[i_] == ',')
                {
                    ++i_;
                    continue;
                }
                if (s_[i_] == ']')
                {
                    ++i_;
                    return true;
                }
                return false;
            }
        }
        if (c == '"')
        {
            v.t = JV::Str;
            return str(v.s);
        }
        if (c == 't' || c == 'f')
        {
            v.t = JV::Bool;
            v.b = c == 't';
            return lit(v.b ? "true" : "false");
        }
        if (c == 'n')
        {
            v.t = JV::Null;
            return lit("null");
        }
        // number
        const size_t start = i_;
        if (s_[i_] == '-')
            ++i_;
        while (i_ < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[i_])) || s_[i_] == '.' || s_[i_] == 'e' || s_[i_] == 'E' ||
                                  s_[i_] == '+' || s_[i_] == '-'))
            ++i_;
        if (i_ == start)
            return false;
        const std::string tok = s_.substr(start, i_ - start);
        char* end = nullptr;
        v.n = std::strtod(tok.c_str(), &end);
        if (end == nullptr || *end != '\0' || !std::isfinite(v.n))
            return false;
        v.t = JV::Num;
        return true;
    }

    const std::string& s_;
    size_t i_ = 0;
};

void jstr(std::string& o, const std::string& s)
{
    o += '"';
    for (const char ch : s)
    {
        const auto c = static_cast<unsigned char>(ch);
        switch (c)
        {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20)
                {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                }
                else
                    o += ch;
        }
    }
    o += '"';
}

std::string num(double v, int decimals = 0)
{
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", decimals, v);
    return b;
}

bool validId(const std::string& id)
{
    if (id.empty() || id.size() > 64)
        return false;
    for (const char c : id)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'))
            return false;
    return true;
}

// ---------------------------------------------------------------- files
bool readSmallFile(const std::filesystem::path& p, std::string& out)
{
    const int fd = ::open(p.c_str(), O_RDONLY);
    if (fd < 0)
        return false;
    out.clear();
    char buf[4096];
    for (;;)
    {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0)
        {
            ::close(fd);
            return false;
        }
        if (n == 0)
            break;
        out.append(buf, static_cast<size_t>(n));
        if (out.size() > (1u << 20)) // far beyond any heartbeat
        {
            ::close(fd);
            return false;
        }
    }
    ::close(fd);
    return true;
}

std::string newInstanceId(int64_t pid)
{
    std::random_device rd;
    char b[48];
    std::snprintf(b, sizeof b, "%lld-%08x%08x", static_cast<long long>(pid), rd(), rd());
    return b;
}

double systemNow()
{
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

std::string fmtSeconds(double s)
{
    char b[32];
    std::snprintf(b, sizeof b, "%.1f", s);
    return b;
}

std::string timestamp(double unixSeconds)
{
    const auto whole = static_cast<time_t>(std::floor(unixSeconds));
    const int ms = static_cast<int>((unixSeconds - std::floor(unixSeconds)) * 1000.0);
    std::tm tm{};
    ::localtime_r(&whole, &tm);
    char b[64];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &tm);
    char o[80];
    std::snprintf(o, sizeof o, "%s.%03d", b, std::min(999, std::max(0, ms)));
    return o;
}

std::string skippedText(const PeerSnapshot& s)
{
    std::string o;
    if (s.skippedStale != 0 || s.skippedBad != 0 || s.skippedFuture != 0)
        o = "skipped-stale=" + std::to_string(s.skippedStale) + "(" + fmtSeconds(s.oldestStaleSeconds) + "s) skipped-bad=" +
            std::to_string(s.skippedBad) + " skipped-future=" + std::to_string(s.skippedFuture);
    return o;
}

std::string displayName(const PeerRecord& r)
{
    return r.trackName.empty() ? std::string("(unnamed)") : r.trackName;
}
} // namespace

// ================================================================= PeerSnapshot
int PeerSnapshot::sameProcess() const
{
    int n = 0;
    for (const auto& e : entries)
        n += e.sameProcess ? 1 : 0;
    return n;
}

int PeerSnapshot::otherProcess() const
{
    return total() - sameProcess();
}

std::string PeerSnapshot::summary() const
{
    if (!valid)
        return "Peers: scanning...";
    std::string s = "Peers: " + std::to_string(total()) + " (same process " + std::to_string(sameProcess()) + ", other process " +
                    std::to_string(otherProcess()) + ")";
    bool first = true;
    for (const auto& e : entries)
    {
        s += first ? ": " : ", ";
        first = false;
        s += displayName(e.rec);
        if (e.isSelf)
            s += " (this)";
        if (!e.hasCapture)
            s += " [no capture]";
        else if (e.length.ok)
            s += " [" + fmtSeconds(e.length.seconds()) + " s]";
        else
            s += " [read failed: " + e.length.error + "]";
    }
    if (!heartbeatError.empty())
        s += " heartbeat-write-error=\"" + heartbeatError + "\"";
    if (!logError.empty())
        s += " log-error=\"" + logError + "\"";
    if (const std::string sk = skippedText(*this); !sk.empty())
        s += " " + sk;
    return s;
}

// ================================================================= PeerRegistry
std::filesystem::path PeerRegistry::defaultPeersDir()
{
    return realHomeDirectory() / "Music" / "HVDA" / "Peers";
}

std::filesystem::path PeerRegistry::defaultLogFile()
{
    return realHomeDirectory() / "Music" / "HVDA" / "Logs" / "peers.log";
}

PeerRegistry::PeerRegistry(Config cfg) : cfg_(std::move(cfg))
{
    pid_ = cfg_.pid ? cfg_.pid() : static_cast<int64_t>(::getpid());
    id_ = newInstanceId(pid_);
    self_.instanceId = id_;
    self_.pid = pid_;
    std::error_code ec;
    if (!cfg_.peersDir.empty())
        std::filesystem::create_directories(cfg_.peersDir, ec);
    auto& l = live();
    std::lock_guard<std::mutex> lk(l.mu);
    l.all.push_back(this);
}

PeerRegistry::~PeerRegistry()
{
    {
        auto& l = live();
        std::lock_guard<std::mutex> lk(l.mu);
        l.all.erase(std::remove(l.all.begin(), l.all.end(), this), l.all.end());
    }
    if (!cfg_.peersDir.empty())
    {
        std::error_code ec;
        std::filesystem::remove(cfg_.peersDir / (id_ + ".json"), ec);
        std::filesystem::remove(cfg_.peersDir / ("." + id_ + ".json.tmp"), ec);
    }
}

double PeerRegistry::now() const
{
    return cfg_.now ? cfg_.now() : systemNow();
}

void PeerRegistry::setIdentity(const std::string& trackName, uint32_t colourARGB)
{
    std::lock_guard<std::mutex> lk(selfMu_);
    if (self_.trackName != trackName || self_.trackColour != colourARGB)
        identityDirty_ = true;
    self_.trackName = trackName;
    self_.trackColour = colourARGB;
}

void PeerRegistry::setCapture(double sampleRate, std::vector<std::pair<int64_t, int64_t>> ranges, const std::string& capturePath)
{
    std::lock_guard<std::mutex> lk(selfMu_);
    self_.sampleRate = sampleRate;
    self_.ranges = std::move(ranges);
    self_.capturePath = capturePath;
}

void PeerRegistry::setSync(const SyncPublish& p)
{
    std::lock_guard<std::mutex> lk(selfMu_);
    const bool same = self_.trackKey == p.trackKey && self_.origin == p.origin && self_.hasStats == p.hasStats && self_.believedLead == p.believedLead
        && self_.choice.manual == p.choice.manual && self_.choice.key == p.choice.key && self_.choice.at == p.choice.at
        && self_.alignState == p.alignState && self_.alignDetail == p.alignDetail
        && self_.stats.coverage == p.stats.coverage && self_.stats.seconds == p.stats.seconds && self_.stats.levelDb == p.stats.levelDb
        && self_.stats.steadiness == p.stats.steadiness && self_.stats.dryness == p.stats.dryness && self_.stats.clipped == p.stats.clipped;
    if (!same)
        identityDirty_ = true;
    self_.trackKey = p.trackKey;
    self_.origin = p.origin;
    self_.hasStats = p.hasStats;
    self_.stats = p.stats;
    self_.believedLead = p.believedLead;
    self_.choice = p.choice;
    self_.alignState = p.alignState;
    self_.alignDetail = p.alignDetail;
}

PeerRecord PeerRegistry::selfCopy() const
{
    std::lock_guard<std::mutex> lk(selfMu_);
    PeerRecord r = self_;
    r.heartbeat = now();
    return r;
}

bool PeerRegistry::due() const
{
    bool dirty;
    {
        std::lock_guard<std::mutex> lk(selfMu_);
        dirty = identityDirty_;
    }
    return dirty || !wroteOnce_ || now() - lastBeat_ >= cfg_.heartbeatSeconds;
}

namespace
{
constexpr size_t kMaxRanges = 8192;

/// At most kMaxRanges ranges: the smallest gaps are merged first (the result covers a little more than
/// the capture, never less), so a fragmented capture never makes its heartbeat undecodable.
std::vector<std::pair<int64_t, int64_t>> capRanges(const std::vector<std::pair<int64_t, int64_t>>& in)
{
    if (in.size() <= kMaxRanges)
        return in;
    std::vector<int64_t> gaps;
    gaps.reserve(in.size() - 1);
    for (size_t i = 1; i < in.size(); ++i)
        gaps.push_back(in[i].first - in[i - 1].second);
    std::vector<int64_t> sorted = gaps;
    const size_t drop = in.size() - kMaxRanges; // gaps to close
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(drop - 1), sorted.end());
    const int64_t limit = sorted[drop - 1];
    std::vector<std::pair<int64_t, int64_t>> out;
    out.push_back(in.front());
    size_t closed = 0;
    for (size_t i = 1; i < in.size(); ++i)
    {
        if (gaps[i - 1] <= limit && closed < drop)
        {
            out.back().second = in[i].second;
            ++closed;
        }
        else
            out.push_back(in[i]);
    }
    return out;
}
} // namespace

std::string PeerRegistry::encode(const PeerRecord& rec)
{
    PeerRecord r = rec;
    r.ranges = capRanges(rec.ranges);
    std::string o = "{\"instanceId\":";
    jstr(o, r.instanceId);
    o += ",\"pid\":" + num(static_cast<double>(r.pid));
    o += ",\"trackName\":";
    jstr(o, r.trackName);
    o += ",\"trackColour\":" + num(static_cast<double>(r.trackColour));
    o += ",\"sampleRate\":" + num(r.sampleRate, 1);
    o += ",\"ranges\":[";
    for (size_t i = 0; i < r.ranges.size(); ++i)
    {
        if (i != 0)
            o += ',';
        o += "[" + num(static_cast<double>(r.ranges[i].first)) + "," + num(static_cast<double>(r.ranges[i].second)) + "]";
    }
    o += "],\"capturePath\":";
    jstr(o, r.capturePath);
    o += ",\"heartbeat\":" + num(r.heartbeat, 3);
    o += ",\"schema\":" + num(static_cast<double>(r.schema));
    o += ",\"trackKey\":";
    jstr(o, r.trackKey);
    o += ",\"origin\":" + num(static_cast<double>(r.origin));
    if (r.hasStats)
    {
        o += ",\"stats\":{\"coverage\":" + num(r.stats.coverage, 4) + ",\"steadiness\":" + num(r.stats.steadiness, 4)
            + ",\"levelDb\":" + num(r.stats.levelDb, 2) + ",\"dryness\":" + num(r.stats.dryness, 4)
            + ",\"seconds\":" + num(r.stats.seconds, 3) + ",\"clipped\":" + num(r.stats.clipped, 5) + "}";
    }
    o += ",\"believedLead\":";
    jstr(o, r.believedLead);
    o += ",\"choice\":{\"manual\":" + std::string(r.choice.manual ? "true" : "false") + ",\"key\":";
    jstr(o, r.choice.key);
    o += ",\"at\":" + num(r.choice.at, 3) + "}";
    o += ",\"align\":{\"state\":";
    jstr(o, r.alignState);
    o += ",\"detail\":";
    jstr(o, r.alignDetail);
    o += "}}\n";
    return o;
}

bool PeerRegistry::decode(const std::string& text, PeerRecord& out)
{
    JV root;
    if (!JParser(text).parseDocument(root) || root.t != JV::Obj)
        return false;
    const JV* id = root.find("instanceId");
    const JV* pid = root.find("pid");
    const JV* hb = root.find("heartbeat");
    if (id == nullptr || id->t != JV::Str || !validId(id->s) || pid == nullptr || pid->t != JV::Num || hb == nullptr || hb->t != JV::Num)
        return false;
    PeerRecord r;
    r.instanceId = id->s;
    r.pid = static_cast<int64_t>(pid->n);
    r.heartbeat = hb->n;
    if (const JV* v = root.find("trackName"))
    {
        if (v->t != JV::Str)
            return false;
        r.trackName = v->s.substr(0, 256);
    }
    if (const JV* v = root.find("trackColour"))
    {
        if (v->t != JV::Num || v->n < 0.0 || v->n > 4294967295.0)
            return false;
        r.trackColour = static_cast<uint32_t>(v->n);
    }
    if (const JV* v = root.find("sampleRate"))
    {
        if (v->t != JV::Num)
            return false;
        r.sampleRate = v->n;
    }
    if (const JV* v = root.find("capturePath"))
    {
        if (v->t != JV::Str)
            return false;
        r.capturePath = v->s;
    }
    if (const JV* v = root.find("ranges"))
    {
        if (v->t != JV::Arr)
            return false;
        for (const JV& p : v->a)
        {
            if (p.t != JV::Arr || p.a.size() != 2 || p.a[0].t != JV::Num || p.a[1].t != JV::Num || p.a[0].n < 0.0 || p.a[1].n <= p.a[0].n)
                return false;
            r.ranges.emplace_back(static_cast<int64_t>(p.a[0].n), static_cast<int64_t>(p.a[1].n));
        }
    }
    // ---- vocal sync fields (schema 2). A schema this reader does not know keeps only the base fields. ----
    int schema = 1;
    if (const JV* v = root.find("schema"))
    {
        if (v->t != JV::Num || v->n < 1.0 || v->n > 1000.0)
            return false;
        schema = static_cast<int>(v->n);
    }
    r.schema = schema;
    if (schema == 2)
    {
        const auto finite = [](double x) { return x == x && x > -1.0e15 && x < 1.0e15; };
        const auto str = [&](const JV& o, const char* k, std::string& dst, size_t cap) {
            const JV* v = o.find(k);
            if (v == nullptr)
                return true;
            if (v->t != JV::Str)
                return false;
            dst = v->s.substr(0, cap);
            return true;
        };
        if (!str(root, "trackKey", r.trackKey, 64) || !str(root, "believedLead", r.believedLead, 64))
            return false;
        if (const JV* v = root.find("origin"))
        {
            if (v->t != JV::Num || !finite(v->n) || v->n < 0.0)
                return false;
            r.origin = static_cast<int64_t>(v->n);
        }
        if (const JV* st = root.find("stats"))
        {
            if (st->t != JV::Obj)
                return false;
            const auto num1 = [&](const char* k, double& dst, double lo, double hi) {
                const JV* v = st->find(k);
                if (v == nullptr)
                    return true;
                if (v->t != JV::Num || !finite(v->n))
                    return false;
                dst = std::clamp(v->n, lo, hi);
                return true;
            };
            if (!num1("coverage", r.stats.coverage, 0, 1) || !num1("steadiness", r.stats.steadiness, 0, 1)
                || !num1("levelDb", r.stats.levelDb, -120, 20) || !num1("dryness", r.stats.dryness, 0, 1)
                || !num1("seconds", r.stats.seconds, 0, 1.0e7) || !num1("clipped", r.stats.clipped, 0, 1))
                return false;
            r.hasStats = true;
        }
        if (const JV* ch = root.find("choice"))
        {
            if (ch->t != JV::Obj)
                return false;
            if (const JV* v = ch->find("manual"))
            {
                if (v->t != JV::Bool)
                    return false;
                r.choice.manual = v->b;
            }
            if (!str(*ch, "key", r.choice.key, 64))
                return false;
            if (const JV* v = ch->find("at"))
            {
                if (v->t != JV::Num || !finite(v->n))
                    return false;
                r.choice.at = std::max(0.0, v->n);
            }
        }
        if (const JV* al = root.find("align"))
        {
            if (al->t != JV::Obj || !str(*al, "state", r.alignState, 32) || !str(*al, "detail", r.alignDetail, 512))
                return false;
        }
    }
    out = std::move(r);
    return true;
}

CaptureLength PeerRegistry::readCaptureLength(const std::filesystem::path& wav)
{
    CaptureLength out;
    if (wav.filename().string() != CaptureStore::kFileName || !wav.is_absolute())
    {
        out.error = "unexpected capture path";
        return out;
    }
    const int fd = ::open(wav.c_str(), O_RDONLY | O_NONBLOCK); // read-only, no flock: never disturbs the writer; a FIFO cannot block us
    if (fd < 0)
    {
        out.error = std::string("open: ") + std::strerror(errno);
        return out;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0)
    {
        out.error = std::string("fstat: ") + std::strerror(errno);
        ::close(fd);
        return out;
    }
    if (!S_ISREG(st.st_mode))
    {
        out.error = "not a regular file";
        ::close(fd);
        return out;
    }
    uint8_t h[4096];
    const ssize_t n = ::pread(fd, h, sizeof h, 0);
    ::close(fd);
    if (n < 12)
    {
        out.error = n < 0 ? std::string("read: ") + std::strerror(errno) : std::string("file too short");
        return out;
    }
    if (std::memcmp(h, "RIFF", 4) != 0 || std::memcmp(h + 8, "WAVE", 4) != 0)
    {
        out.error = "not a WAV file";
        return out;
    }
    const auto u32 = [&](size_t o) { return static_cast<uint32_t>(h[o]) | (static_cast<uint32_t>(h[o + 1]) << 8) | (static_cast<uint32_t>(h[o + 2]) << 16) | (static_cast<uint32_t>(h[o + 3]) << 24); };
    const auto u16 = [&](size_t o) { return static_cast<uint32_t>(h[o]) | (static_cast<uint32_t>(h[o + 1]) << 8); };
    uint32_t channels = 0, rate = 0, blockAlign = 0;
    size_t pos = 12;
    while (pos + 8 <= static_cast<size_t>(n))
    {
        const uint32_t size = u32(pos + 4);
        if (std::memcmp(h + pos, "fmt ", 4) == 0 && pos + 8 + 16 <= static_cast<size_t>(n))
        {
            channels = u16(pos + 10);
            rate = u32(pos + 12);
            blockAlign = u16(pos + 20);
        }
        else if (std::memcmp(h + pos, "data", 4) == 0)
        {
            if (channels == 0 || rate == 0 || blockAlign == 0)
            {
                out.error = "data before fmt";
                return out;
            }
            const int64_t avail = std::max<int64_t>(0, static_cast<int64_t>(st.st_size) - static_cast<int64_t>(pos + 8));
            const int64_t bytes = std::min<int64_t>(size, avail); // a growing file: never beyond what exists
            out.frames = bytes / static_cast<int64_t>(blockAlign);
            out.sampleRate = rate;
            out.channels = static_cast<int>(channels);
            out.ok = true;
            return out;
        }
        pos += 8 + static_cast<size_t>(size) + (size & 1u);
    }
    out.error = "no data chunk";
    return out;
}

bool PeerRegistry::writeHeartbeat()
{
    if (cfg_.peersDir.empty())
        return false;
    const PeerRecord r = selfCopy();
    const std::string text = encode(r);
    std::string err;
    const auto errno_ = [](const char* what) { return std::string(what) + ": " + std::strerror(errno); };
    std::error_code ec;
    std::filesystem::create_directories(cfg_.peersDir, ec);
    if (ec)
        err = "create_directories: " + ec.message();
    const auto tmp = cfg_.peersDir / ("." + id_ + ".json.tmp");
    const auto dst = cfg_.peersDir / (id_ + ".json");
    if (err.empty())
    {
        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0)
            err = errno_("open");
        else
        {
            size_t off = 0;
            while (off < text.size())
            {
                const ssize_t w = ::write(fd, text.data() + off, text.size() - off);
                if (w <= 0)
                {
                    err = errno_("write");
                    break;
                }
                off += static_cast<size_t>(w);
            }
            ::close(fd);
            if (err.empty() && ::rename(tmp.c_str(), dst.c_str()) != 0)
                err = errno_("rename");
            if (!err.empty())
                ::unlink(tmp.c_str());
        }
    }
    heartbeatError_ = err;
    lastBeat_ = r.heartbeat;
    wroteOnce_ = true;
    {
        std::lock_guard<std::mutex> lk(selfMu_);
        identityDirty_ = false;
    }
    return err.empty();
}

bool PeerRegistry::tick()
{
    if (due())
        writeHeartbeat();
    else
        return false;
    return refresh();
}

bool PeerRegistry::refresh()
{
    const double t = now();
    PeerSnapshot s;
    s.valid = true;
    PeerEntry me;
    me.rec = selfCopy();
    me.isSelf = true;
    me.sameProcess = true;
    me.hasCapture = !me.rec.capturePath.empty();
    s.entries.push_back(std::move(me));

    std::set<std::string> seen{id_};
    std::vector<PeerEntry> others;
    // in process
    {
        auto& l = live();
        std::lock_guard<std::mutex> lk(l.mu);
        for (PeerRegistry* p : l.all)
            if (p != this && p->cfg_.peersDir == cfg_.peersDir && seen.insert(p->id_).second)
            {
                PeerEntry e;
                e.rec = p->selfCopy();
                e.sameProcess = true;
                e.hasCapture = !e.rec.capturePath.empty();
                others.push_back(std::move(e));
            }
    }
    // other files
    if (!cfg_.peersDir.empty())
    {
        std::error_code ec;
        std::filesystem::directory_iterator it(cfg_.peersDir, ec), end;
        for (; !ec && it != end; it.increment(ec))
        {
            const auto& path = it->path();
            const std::string fname = path.filename().string();
            if (!fname.empty() && fname.front() == '.')
            {
                // a heartbeat temp file: another instance's write in flight, or a crash leftover
                struct stat tst{};
                if (path.extension() == ".tmp" && fname != "." + id_ + ".json.tmp" && ::stat(path.c_str(), &tst) == 0 &&
                    t - static_cast<double>(tst.st_mtime) > cfg_.cleanupSeconds)
                {
                    std::error_code rec;
                    std::filesystem::remove(path, rec);
                }
                continue;
            }
            if (path.extension() != ".json")
                continue;
            std::string text;
            PeerRecord r;
            if (!readSmallFile(path, text) || !decode(text, r))
            {
                ++s.skippedBad; // malformed or vanished
                continue;
            }
            const double age = t - r.heartbeat;
            if (age > cfg_.cleanupSeconds && !seen.count(r.instanceId))
            {
                std::error_code rec;
                std::filesystem::remove(path, rec); // a dead instance's leftover
                continue;
            }
            if (age >= cfg_.staleSeconds && !seen.count(r.instanceId))
            {
                ++s.skippedStale;
                s.oldestStaleSeconds = std::max(s.oldestStaleSeconds, age);
                continue;
            }
            if (age < -cfg_.staleSeconds)
            {
                ++s.skippedFuture;
                continue;
            }
            if (!seen.insert(r.instanceId).second)
                continue; // already known (in process, or this very instance's file)
            PeerEntry e;
            e.sameProcess = r.pid == pid_;
            e.viaFile = true;
            e.hasCapture = !r.capturePath.empty();
            e.rec = std::move(r);
            others.push_back(std::move(e));
        }
    }
    std::sort(others.begin(), others.end(), [](const PeerEntry& a, const PeerEntry& b) {
        if (a.rec.trackName != b.rec.trackName)
            return a.rec.trackName < b.rec.trackName;
        return a.rec.instanceId < b.rec.instanceId;
    });
    for (auto& e : others)
        s.entries.push_back(std::move(e));
    for (auto& e : s.entries)
        if (e.hasCapture)
            e.length = readCaptureLength(e.rec.capturePath);

    s.heartbeatError = heartbeatError_;
    logIfChanged(s); // also fills s.logError
    bool changed;
    {
        std::lock_guard<std::mutex> lk(snapMu_);
        changed = !snap_.valid || snap_.summary() != s.summary();
        snap_ = s;
    }
    return changed;
}

PeerSnapshot PeerRegistry::snapshot() const
{
    std::lock_guard<std::mutex> lk(snapMu_);
    return snap_;
}

std::string PeerRegistry::logLine(const PeerSnapshot& s) const
{
    std::string o = timestamp(now()) + " inst=" + id_ + " pid=" + std::to_string(pid_) + " track=\"" + displayName(s.entries.front().rec) + "\"" +
                    " peers=" + std::to_string(s.total()) + " same-process=" + std::to_string(s.sameProcess()) +
                    " other-process=" + std::to_string(s.otherProcess());
    if (!s.heartbeatError.empty())
        o += " heartbeat-write-error=\"" + s.heartbeatError + "\"";
    if (const std::string sk = skippedText(s); !sk.empty())
        o += " " + sk;
    for (const auto& e : s.entries)
    {
        o += " | \"" + displayName(e.rec) + "\" inst=" + e.rec.instanceId + " pid=" + std::to_string(e.rec.pid) +
             (e.sameProcess ? " same-process" : " other-process") + (e.isSelf ? " self" : "") + (e.viaFile ? " via-file" : " via-memory");
        if (!e.hasCapture)
            o += " no-capture";
        else if (e.length.ok)
            o += " capture-length=" + fmtSeconds(e.length.seconds()) + "s";
        else
            o += " capture-read-error=\"" + e.length.error + "\"";
    }
    return o;
}

void PeerRegistry::logIfChanged(PeerSnapshot& s)
{
    s.logError = logError_; // what the previous attempt hit (cleared by a success below)
    if (cfg_.logFile.empty())
        return;
    // A change is another peer set, another process type, a read result flip, a different whole second of
    // capture length (a capture that grows does not log every heartbeat), a write error or another number
    // of skipped files (their age is not part of it: it grows every second).
    std::string sig;
    for (const auto& e : s.entries)
    {
        sig += e.rec.instanceId + "|" + std::to_string(e.rec.pid) + "|" + (e.sameProcess ? "s" : "o") + "|" + e.rec.trackName + "|";
        sig += !e.hasCapture ? "none" : e.length.ok ? std::to_string(static_cast<long long>(std::floor(e.length.seconds()))) : "err:" + e.length.error;
        sig += ";";
    }
    sig += "hb:" + s.heartbeatError + ";skip:" + std::to_string(s.skippedStale) + "," + std::to_string(s.skippedBad) + "," +
           std::to_string(s.skippedFuture);
    if (sig == lastSignature_)
        return;
    lastSignature_ = sig;
    std::string err;
    const std::string line = logLine(s) + "\n";
    std::error_code ec;
    std::filesystem::create_directories(cfg_.logFile.parent_path(), ec);
    if (ec)
        err = "create_directories: " + ec.message();
    else
    {
        struct stat st{};
        if (::stat(cfg_.logFile.c_str(), &st) == 0 && st.st_size > (1 << 20))
            std::filesystem::rename(cfg_.logFile, cfg_.logFile.string() + ".1", ec);
        const int fd = ::open(cfg_.logFile.c_str(), O_WRONLY | O_APPEND | O_CREAT, 0644);
        if (fd < 0)
            err = std::string("open: ") + std::strerror(errno);
        else
        {
            if (::write(fd, line.data(), line.size()) != static_cast<ssize_t>(line.size())) // one write: instances never interleave
                err = std::string("write: ") + std::strerror(errno);
            ::close(fd);
        }
    }
    logError_ = err;
    s.logError = err;
    if (!err.empty()) // the line must not be lost: stderr (the host's log) instead
        std::fprintf(stderr, "[HVDA peers] cannot write %s (%s): %s", cfg_.logFile.c_str(), err.c_str(), line.c_str());
}
} // namespace hvda::plugin
