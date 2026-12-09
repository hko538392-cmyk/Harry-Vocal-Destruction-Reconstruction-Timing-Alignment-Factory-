#include <hvda/align/Lead.h>

#include <algorithm>
#include <cmath>
#include <map>

namespace hvda
{
namespace
{
double toDb(double meanSquare)
{
    return meanSquare > 1.0e-12 ? 10.0 * std::log10(meanSquare) : -120.0;
}
double clamp01(double x)
{
    return std::clamp(x, 0.0, 1.0);
}
} // namespace

VocalStats computeVocalStats(const float* mono, size_t n, double sr, const std::vector<std::pair<int64_t, int64_t>>& spans,
                             const std::vector<Segment>& segments)
{
    VocalStats out;
    if (mono == nullptr || !(sr > 0.0) || n == 0)
        return out;
    int64_t captured = 0;
    for (const auto& s : spans)
        captured += std::max<int64_t>(0, std::min<int64_t>(s.second, static_cast<int64_t>(n)) - std::max<int64_t>(0, s.first));
    out.seconds = static_cast<double>(captured) / sr;
    if (captured <= 0)
        return out;
    double voicedSq = 0.0, silSq = 0.0;
    int64_t voicedN = 0, silN = 0, clippedN = 0;
    std::vector<double> segDb;
    for (const Segment& g : segments)
    {
        const bool voiced = g.cls == SegmentClass::Voiced || g.cls == SegmentClass::Creak;
        if (!voiced && g.cls != SegmentClass::Silence)
            continue;
        for (const auto& sp : spans)
        {
            const int64_t a = std::max({g.start, sp.first, int64_t{0}});
            const int64_t b = std::min({g.end, sp.second, static_cast<int64_t>(n)});
            if (b <= a)
                continue;
            double sq = 0.0;
            int64_t clip = 0;
            for (int64_t i = a; i < b; ++i)
            {
                const double v = mono[i];
                sq += v * v;
                if (std::fabs(v) >= 0.999)
                    ++clip;
            }
            if (voiced)
            {
                voicedSq += sq;
                voicedN += b - a;
                clippedN += clip;
                if (b - a >= static_cast<int64_t>(0.05 * sr))
                    segDb.push_back(toDb(sq / static_cast<double>(b - a)));
            }
            else
            {
                silSq += sq;
                silN += b - a;
            }
        }
    }
    out.coverage = static_cast<double>(voicedN) / static_cast<double>(captured);
    if (voicedN == 0)
        return out;
    out.levelDb = toDb(voicedSq / static_cast<double>(voicedN));
    out.clipped = static_cast<double>(clippedN) / static_cast<double>(voicedN);
    if (segDb.size() >= 3)
    {
        double m = 0.0;
        for (double d : segDb)
            m += d;
        m /= static_cast<double>(segDb.size());
        double v = 0.0;
        for (double d : segDb)
            v += (d - m) * (d - m);
        const double sd = std::sqrt(v / static_cast<double>(segDb.size()));
        out.steadiness = clamp01(1.0 - (sd - 3.0) / 9.0);
    }
    else
        out.steadiness = 0.5;
    if (silN >= static_cast<int64_t>(0.2 * sr))
        out.dryness = clamp01((out.levelDb - toDb(silSq / static_cast<double>(silN)) - 15.0) / 35.0);
    else
        out.dryness = 0.5; // no gaps to judge by
    return out;
}

double scoreStats(const VocalStats& s)
{
    const double cov = clamp01(s.coverage / 0.6);
    double level = 1.0;
    if (s.levelDb < -24.0)
        level = clamp01((s.levelDb + 50.0) / 26.0);
    else if (s.levelDb > -9.0)
        level = clamp01((-1.0 - s.levelDb) / 8.0);
    level *= 1.0 - std::min(1.0, s.clipped * 5.0);
    const double len = s.seconds <= 2.0 ? 0.0 : clamp01(std::log2(s.seconds / 2.0) / std::log2(60.0));
    return 0.35 * cov + 0.15 * clamp01(s.steadiness) + 0.15 * level + 0.15 * clamp01(s.dryness) + 0.20 * len;
}

bool isLeadCandidate(const VocalStats& s)
{
    return s.seconds >= 2.0 && s.coverage > 0.05;
}

LeadDecision electLead(const std::vector<LeadInput>& peers, double margin)
{
    LeadDecision d;
    // 1. the newest user choice, if its target is here with a capture
    const LeadInput* chooser = nullptr;
    for (const LeadInput& p : peers)
        if (p.choice.at > 0.0 && (chooser == nullptr || p.choice.at > chooser->choice.at || (p.choice.at == chooser->choice.at && p.key < chooser->key)))
            chooser = &p;
    if (chooser != nullptr && chooser->choice.manual)
        for (const LeadInput& p : peers)
            if (p.key == chooser->choice.key && p.hasCapture)
            {
                d.key = p.key;
                d.why = LeadDecision::Why::Manual;
                d.score = p.hasStats ? scoreStats(p.stats) : 0.0;
                return d;
            }

    // 2. automatic
    std::map<std::string, double> score; // candidates only (ordered by key: deterministic)
    for (const LeadInput& p : peers)
        if (p.hasCapture && p.hasStats && isLeadCandidate(p.stats))
            score[p.key] = scoreStats(p.stats);
    if (score.empty())
        return d;
    const std::string* best = nullptr;
    for (const auto& kv : score)
        if (best == nullptr || kv.second > score[*best] + 1.0e-12)
            best = &kv.first;
    // the incumbent: the most common believedLead among peers that is still a candidate (ties: smaller key)
    std::map<std::string, int> votes;
    for (const LeadInput& p : peers)
        if (!p.believedLead.empty() && score.count(p.believedLead) != 0)
            ++votes[p.believedLead];
    const std::string* inc = nullptr;
    for (const auto& kv : votes)
        if (inc == nullptr || kv.second > votes[*inc])
            inc = &kv.first;
    d.why = LeadDecision::Why::Score;
    d.key = *best;
    if (inc != nullptr && *inc != *best && score[*best] - score[*inc] < margin)
    {
        d.key = *inc;
        d.why = LeadDecision::Why::Incumbent;
    }
    else if (peers.size() == 1)
        d.why = LeadDecision::Why::Only;
    d.score = score[d.key];
    return d;
}
} // namespace hvda
