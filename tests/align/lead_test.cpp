#include <catch2/catch_test_macros.hpp>

#include <hvda/align/Lead.h>
#include <hvda/analysis/PitchTrack.h>

#include "Phrase.h"

#include <algorithm>
#include <cmath>

using namespace hvda;
using namespace hvda::signals;

namespace
{
constexpr double kSr = 24000.0;

VocalStats statsOf(const AudioBuffer& b)
{
    const auto& x = b.data[0];
    const PitchTrack t = trackPitch(x.data(), x.size(), b.sampleRate);
    const auto seg = classifySegments(x.data(), x.size(), b.sampleRate, t);
    return computeVocalStats(x.data(), x.size(), b.sampleRate, {{0, static_cast<int64_t>(x.size())}}, seg);
}

LeadInput peer(const std::string& key, double coverage, double seconds = 60.0, double level = -18.0, double dry = 0.9,
               double steady = 0.8)
{
    LeadInput p;
    p.key = key;
    p.hasCapture = true;
    p.hasStats = true;
    p.stats.coverage = coverage;
    p.stats.seconds = seconds;
    p.stats.levelDb = level;
    p.stats.dryness = dry;
    p.stats.steadiness = steady;
    return p;
}
} // namespace

TEST_CASE("stats: a fuller, drier, steadier take scores higher", "[lead][stats]")
{
    const auto syl = leadPhrase(30.0);
    const AudioBuffer full = renderPhrase(syl, 30.0, kSr, 1.0);
    // sparse: every fourth syllable only
    std::vector<Syllable> sparse;
    for (size_t i = 0; i < syl.size(); i += 4)
        sparse.push_back(syl[i]);
    const AudioBuffer thin = renderPhrase(sparse, 30.0, kSr, 1.0);
    const AudioBuffer noisy = renderPhrase(syl, 30.0, kSr, 1.0, 0.04);
    const AudioBuffer quiet = renderPhrase(syl, 30.0, kSr, 0.02);

    const VocalStats sf = statsOf(full), st = statsOf(thin), sn = statsOf(noisy), sq = statsOf(quiet);
    CHECK(sf.coverage > st.coverage + 0.1);
    CHECK(sf.dryness > sn.dryness + 0.1);
    CHECK(sf.levelDb > sq.levelDb + 20.0);
    CHECK(std::fabs(sf.seconds - 30.0) < 0.01);
    CHECK(scoreStats(sf) > scoreStats(st));
    CHECK(scoreStats(sf) > scoreStats(sn));
    CHECK(scoreStats(sf) > scoreStats(sq));
    for (const VocalStats* s : {&sf, &st, &sn, &sq})
    {
        CHECK(scoreStats(*s) >= 0.0);
        CHECK(scoreStats(*s) <= 1.0);
    }
}

TEST_CASE("stats: silence, clipping and tiny captures are measured sanely", "[lead][stats][hostile]")
{
    const AudioBuffer sil = silence(10.0, kSr);
    const VocalStats ss = statsOf(sil);
    CHECK(ss.coverage == 0.0);
    CHECK_FALSE(isLeadCandidate(ss));
    CHECK(scoreStats(ss) < 0.3);

    const auto syl = leadPhrase(20.0);
    AudioBuffer clip = renderPhrase(syl, 20.0, kSr, 1.0);
    for (auto& s : clip.data[0])
        s = std::clamp(s * 20.0f, -1.0f, 1.0f);
    const VocalStats sc = statsOf(clip);
    const VocalStats sn = statsOf(renderPhrase(syl, 20.0, kSr, 1.0));
    CHECK(sc.clipped > 0.05);
    CHECK(scoreStats(sc) < scoreStats(sn));

    const AudioBuffer tiny = renderPhrase(leadPhrase(20.0), 0.5, kSr);
    CHECK_FALSE(isLeadCandidate(statsOf(tiny)));

    // no spans: nothing captured
    const auto& x = sn.seconds > 0 ? clip.data[0] : clip.data[0];
    const VocalStats none = computeVocalStats(x.data(), x.size(), kSr, {}, {});
    CHECK(none.seconds == 0.0);
    CHECK_FALSE(isLeadCandidate(none));
}

TEST_CASE("election: highest score wins and the result does not depend on order", "[lead][election]")
{
    std::vector<LeadInput> p = {peer("b", 0.5), peer("a", 0.8), peer("c", 0.3)};
    const auto d1 = electLead(p);
    std::reverse(p.begin(), p.end());
    const auto d2 = electLead(p);
    CHECK(d1.key == "a");
    CHECK(d1.why == LeadDecision::Why::Score);
    CHECK(d2.key == d1.key);
}

TEST_CASE("election: equal scores break to the smaller key, on every ordering", "[lead][election][hostile]")
{
    std::vector<LeadInput> p = {peer("zeta", 0.6), peer("alpha", 0.6), peer("mid", 0.6)};
    for (int i = 0; i < 6; ++i)
    {
        CHECK(electLead(p).key == "alpha");
        std::next_permutation(p.begin(), p.end(), [](const LeadInput& a, const LeadInput& b) { return a.key < b.key; });
    }
}

TEST_CASE("election: one instance leads itself; nobody leads without a candidate", "[lead][election][hostile]")
{
    auto d = electLead({peer("solo", 0.7)});
    CHECK(d.key == "solo");
    CHECK(d.why == LeadDecision::Why::Only);

    CHECK(electLead({}).why == LeadDecision::Why::None);
    LeadInput nocap;
    nocap.key = "n";
    CHECK(electLead({nocap}).why == LeadDecision::Why::None);
    LeadInput shortOne = peer("short", 0.9, 1.0);
    CHECK(electLead({shortOne}).why == LeadDecision::Why::None);
    // a short one never beats a usable one
    CHECK(electLead({shortOne, peer("ok", 0.2, 30.0)}).key == "ok");
}

TEST_CASE("election: stays with the incumbent unless clearly beaten (no flapping)", "[lead][election]")
{
    std::vector<LeadInput> p = {peer("a", 0.30), peer("b", 0.32)};
    p[0].believedLead = p[1].believedLead = "a";
    auto d = electLead(p);
    CHECK(d.key == "a");
    CHECK(d.why == LeadDecision::Why::Incumbent);
    // wobble the scores back and forth within the margin: never flips
    for (int i = 0; i < 20; ++i)
    {
        p[0].stats.coverage = 0.29 + 0.01 * (i % 3);
        p[1].stats.coverage = 0.30 + 0.01 * ((i + 1) % 3);
        CHECK(electLead(p).key == "a");
    }
    // a clearly better challenger takes over
    p[1] = peer("b", 0.95, 120.0, -18.0, 0.99, 0.95);
    p[0] = peer("a", 0.35, 20.0, -30.0, 0.5, 0.5);
    p[0].believedLead = p[1].believedLead = "a";
    CHECK(electLead(p).key == "b");
    // a vanished incumbent is simply gone: best score
    std::vector<LeadInput> q = {peer("b", 0.5), peer("c", 0.4)};
    q[0].believedLead = q[1].believedLead = "a";
    CHECK(electLead(q).key == "b");
}

TEST_CASE("election: manual choice wins, newest wins, auto clears it", "[lead][election]")
{
    std::vector<LeadInput> p = {peer("a", 0.9), peer("b", 0.2), peer("c", 0.5)};
    p[1].choice = {true, "b", 100.0};
    auto d = electLead(p);
    CHECK(d.key == "b");
    CHECK(d.why == LeadDecision::Why::Manual);
    // a newer manual choice elsewhere wins
    p[2].choice = {true, "c", 200.0};
    CHECK(electLead(p).key == "c");
    // an even newer Auto returns to the election
    p[0].choice = {false, "", 300.0};
    d = electLead(p);
    CHECK(d.key == "a");
    CHECK(d.why != LeadDecision::Why::Manual);
    // the chosen peer vanishes: auto while it is gone
    p[0].choice = {};
    p.erase(p.begin() + 2); // c leaves
    p[1].choice = {};
    p[0].choice = {};
    std::vector<LeadInput> r = {peer("a", 0.9), peer("b", 0.2)};
    r[0].choice = {true, "zzz", 50.0}; // chose a peer that is not here
    CHECK(electLead(r).key == "a");
    // a manual lead needs only a capture, not a good score
    std::vector<LeadInput> s = {peer("a", 0.9), peer("weak", 0.01, 1.0)};
    s[0].choice = {true, "weak", 10.0};
    CHECK(electLead(s).key == "weak");
}
