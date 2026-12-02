#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace hvda
{
/// Pitch edit as a function of source time: cents (100 per semitone) at source-sample knots,
/// piecewise-linear between knots, held constant before the first and after the last knot.
/// Knots must be sorted by position. Empty = 0 everywhere (no edit).
struct PitchMap
{
    std::vector<std::pair<int64_t, float>> cents;

    float centsAt(int64_t src) const;
    /// Same as centsAt at a fractional source position (no rounding).
    double centsAtExact(double src) const;
};

/// Source-to-output time map: (source sample, output sample) knots, monotonic non-decreasing in both,
/// piecewise-linear between knots and extrapolated with slope 1 (a pure offset) outside them.
/// Empty = identity. A single knot is a pure offset.
struct TimeMap
{
    std::vector<std::pair<int64_t, int64_t>> srcToOut;

    int64_t outAt(int64_t src) const;   ///< rounded outAtExact
    int64_t srcAt(int64_t out) const;   ///< rounded srcAtExact
    double outAtExact(double src) const;
    /// Inverse of outAtExact; on a flat stretch (several sources mapping to one output) the first.
    double srcAtExact(double out) const;
};
} // namespace hvda
