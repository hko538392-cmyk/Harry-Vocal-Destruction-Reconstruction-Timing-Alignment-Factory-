#pragma once

#include <cstdint>

namespace hvda
{
/// Half-open sample range [start, end) in source samples.
struct SampleRange
{
    int64_t start = 0;
    int64_t end = 0;

    friend bool operator==(const SampleRange& a, const SampleRange& b) { return a.start == b.start && a.end == b.end; }
    friend bool operator!=(const SampleRange& a, const SampleRange& b) { return !(a == b); }
};
} // namespace hvda
