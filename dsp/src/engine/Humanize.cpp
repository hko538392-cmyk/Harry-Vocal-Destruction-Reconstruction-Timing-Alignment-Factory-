#include <hvda/engine/Humanize.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace hvda
{
double humanizeNoteWeight(double noteSec, const HumanizeParams& p)
{
    const double span = p.fullCorrectionSec - p.noCorrectionSec;
    if (span <= 0.0)
        return noteSec >= p.fullCorrectionSec ? 1.0 : 0.0;
    const double x = std::clamp((noteSec - p.noCorrectionSec) / span, 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

namespace
{
struct Frame
{
    int64_t pos;
    double cents;
};

double med3(double a, double b, double c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); }
} // namespace

PitchMap humanizedCorrection(const std::vector<CrudeNote>& notes, const PitchTrack& track, double sr,
                             const HumanizeParams& p)
{
    PitchMap pm;
    if (notes.empty() || sr <= 0.0)
        return pm;

    std::vector<double> shift(notes.size());
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const double c = notes[i].centreCents;
        const double d = static_cast<double>(notes[i].range.end - notes[i].range.start) / sr;
        shift[i] = p.strength * humanizeNoteWeight(d, p) * (std::round(c / 100.0) * 100.0 - c);
    }

    // Voiced track frames (cents re A4), smoothed with a 3-frame median over consecutive voiced frames.
    std::vector<Frame> fr;
    for (const auto& f : track.frames)
        if (f.voiced && f.hz > 0.0f)
            fr.push_back({f.samplePos, 1200.0 * std::log2(static_cast<double>(f.hz) / 440.0)});
    std::vector<Frame> sm = fr;
    const int64_t hop = track.hop > 0 ? track.hop : 1;
    for (size_t k = 1; k + 1 < fr.size(); ++k)
        if (fr[k].pos - fr[k - 1].pos == hop && fr[k + 1].pos - fr[k].pos == hop)
            sm[k].cents = med3(fr[k - 1].cents, fr[k].cents, fr[k + 1].cents);
    // Region detection uses a vibrato-robust copy: a centred moving average over +/- detectHalfFrames
    // consecutive voiced frames (so the 10 % / 90 % picks do not land on vibrato crests).
    std::vector<double> det(sm.size());
    for (size_t k = 0; k < sm.size(); ++k)
    {
        double acc = sm[k].cents;
        int cnt = 1;
        for (int d = 1; d <= p.detectHalfFrames; ++d)
        {
            const size_t lo = k >= static_cast<size_t>(d) ? k - static_cast<size_t>(d) : k, hi = k + static_cast<size_t>(d);
            if (lo == k || hi >= sm.size() || sm[k].pos - sm[lo].pos != d * hop || sm[hi].pos - sm[k].pos != d * hop)
                break;
            acc += sm[lo].cents + sm[hi].cents;
            cnt += 2;
        }
        det[k] = acc / cnt;
    }

    auto push = [&](int64_t pos, double c) {
        if (!pm.cents.empty() && pos <= pm.cents.back().first)
            pos = pm.cents.back().first + 1;
        pm.cents.emplace_back(pos, static_cast<float>(c));
    };

    const int64_t side = std::max<int64_t>(1, std::llround(p.maxGlideSideSec * sr));
    // Per note: [holdStart, holdEnd] where the note's own shift is held; transitions fill the rest.
    int64_t nextHoldStart = notes.front().range.start;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const auto& n = notes[i];
        const int64_t holdStart = std::max(nextHoldStart, n.range.start);
        nextHoldStart = n.range.end; // overwritten by a transition below
        const bool adjNext = i + 1 < notes.size() && notes[i + 1].range.start <= n.range.end;
        if (!adjNext)
        {
            push(holdStart, shift[i]);
            push(std::max(holdStart, n.range.end - 1), shift[i]);
            continue;
        }
        const auto& m = notes[i + 1];
        const int64_t boundary = n.range.end;
        const double cA = n.centreCents, cB = m.centreCents, sA = shift[i], sB = shift[i + 1];
        const int64_t lenA = n.range.end - n.range.start, lenB = m.range.end - m.range.start;
        const int64_t lo = std::max(boundary - side, n.range.start + lenA / 4);
        const int64_t hi = std::min(boundary + side, m.range.end - lenB / 4);

        // Glide region on the source contour.
        bool glide = false;
        int64_t tA = 0, tB = 0;
        std::vector<std::pair<int64_t, double>> phi; // (pos, progress of the 3-frame-median contour)
        std::vector<double> phiDet;
        if (std::fabs(cB - cA) >= p.minGlideCents)
        {
            const auto first = std::lower_bound(sm.begin(), sm.end(), lo, [](const Frame& f, int64_t v) { return f.pos < v; });
            std::vector<std::pair<int64_t, double>> w;
            std::vector<double> wd;
            for (auto it = first; it != sm.end() && it->pos <= hi; ++it)
            {
                w.emplace_back(it->pos, (it->cents - cA) / (cB - cA));
                wd.push_back((det[static_cast<size_t>(it - sm.begin())] - cA) / (cB - cA));
            }
            int a = -1, b = -1;
            for (int k = 0; k < static_cast<int>(w.size()); ++k)
            {
                if (w[static_cast<size_t>(k)].first <= boundary && wd[static_cast<size_t>(k)] <= p.glideLo)
                    a = k;
                if (b < 0 && w[static_cast<size_t>(k)].first >= boundary && wd[static_cast<size_t>(k)] >= p.glideHi)
                    b = k;
            }
            if (a >= 0 && b > a)
            {
                glide = true;
                tA = w[static_cast<size_t>(a)].first;
                tB = w[static_cast<size_t>(b)].first;
                phi.assign(w.begin() + a, w.begin() + b + 1);
            }
        }
        // Where the (3-frame-median) contour itself makes the move: its 10 %..90 % progress span.
        int64_t m10 = tA, m90 = tB;
        if (glide)
        {
            const double pa = phi.front().second, pb = phi.back().second;
            bool f10 = false, f90 = false;
            for (const auto& q : phi)
            {
                const double f = (pb - pa) != 0.0 ? (q.second - pa) / (pb - pa) : 0.0;
                if (!f10 && f >= 0.1) { m10 = q.first; f10 = true; }
                if (!f90 && f >= 0.9) { m90 = q.first; f90 = true; }
            }
        }
        if (glide && static_cast<double>(std::min(tB - tA, m90 - m10)) < p.minGlideSpanSec * sr)
        {
            // A near-instant source jump: centre a minGlideSpanSec linear ramp on it (hidden by the jump).
            const int64_t c = (m10 + m90) / 2, h = std::max<int64_t>(1, std::llround(0.5 * p.minGlideSpanSec * sr));
            glide = false;
            tA = std::max({c - h, holdStart, n.range.start + lenA / 4});
            tB = std::min(c + h, m.range.end - lenB / 4);
            if (tB <= tA)
                tB = tA + 1;
        }
        else if (!glide)
        {
            const int64_t h = std::max<int64_t>(1, std::llround(p.fallbackHalfSec * sr));
            tA = std::max(boundary - std::min(h, lenA / 4), holdStart);
            tB = std::min(boundary + std::min(h, lenB / 4), m.range.end - 1);
            if (tB <= tA)
                tB = tA + 1;
        }
        push(holdStart, sA);
        push(std::max(holdStart, tA), sA);
        if (glide)
        {
            // Shift = sA + (sB - sA) * (alpha * follow + (1 - alpha) * tau). follow: the contour's progress
            // renormalised to the region's ends (continuous with the held shifts); tau: linear in time.
            // Following the contour scales everything riding on it (vibrato, wobble) by
            // 1 + alpha * (sB - sA) / ((cB - cA) * (pb - pa)); alpha caps that at 1 +/- maxContourGain, so a
            // small interval with deep vibrato never gets its vibrato inverted or amplified.
            const double pa = phi.front().second, pb = phi.back().second, ds = sB - sA;
            double alpha = 0.0;
            if (pb - pa >= 0.5)
                alpha = std::fabs(ds) < 1e-9 ? 1.0
                                             : std::min(1.0, p.maxContourGain * std::fabs(cB - cA) * (pb - pa) / std::fabs(ds));
            const double span = static_cast<double>(tB - tA);
            for (size_t k = 1; k + 1 < phi.size(); ++k)
                if (phi[k].first > pm.cents.back().first) // never bunch knots behind an earlier transition
                {
                    const double follow = std::clamp((phi[k].second - pa) / (pb - pa), 0.0, 1.0);
                    const double tau = static_cast<double>(phi[k].first - tA) / span;
                    push(phi[k].first, sA + ds * (alpha * follow + (1.0 - alpha) * tau));
                }
        }
        push(tB, sB);
        nextHoldStart = tB;
    }
    return pm;
}
} // namespace hvda
