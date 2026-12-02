#pragma once

// Internal to hvda_dsp (not a public header): radix-2 complex FFT shared by the analysis and align code.

#include <complex>
#include <cstddef>
#include <utility>
#include <vector>

namespace hvda::detail
{
inline constexpr double kFftPi = 3.14159265358979323846;

/// Radix-2 complex FFT (double, deterministic, preplanned). `size` must be a power of two.
class Fft
{
public:
    explicit Fft(int size) : n_(size), rev_(static_cast<size_t>(size)), tw_(static_cast<size_t>(size / 2))
    {
        int bits = 0;
        while ((1 << bits) < n_)
            ++bits;
        for (int i = 0; i < n_; ++i)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                r |= ((i >> b) & 1) << (bits - 1 - b);
            rev_[static_cast<size_t>(i)] = r;
        }
        for (int k = 0; k < n_ / 2; ++k)
            tw_[static_cast<size_t>(k)] = std::polar(1.0, -2.0 * kFftPi * k / n_);
    }

    /// In place. inverse = true computes the unscaled inverse transform.
    void run(std::complex<double>* x, bool inverse) const
    {
        for (int i = 0; i < n_; ++i)
        {
            const int r = rev_[static_cast<size_t>(i)];
            if (r > i)
                std::swap(x[i], x[r]);
        }
        for (int len = 2; len <= n_; len <<= 1)
        {
            const int half = len / 2, step = n_ / len;
            for (int s = 0; s < n_; s += len)
                for (int k = 0; k < half; ++k)
                {
                    std::complex<double> w = tw_[static_cast<size_t>(k * step)];
                    if (inverse)
                        w = std::conj(w);
                    const std::complex<double> a = x[s + k];
                    const std::complex<double> b = x[s + k + half] * w;
                    x[s + k] = a + b;
                    x[s + k + half] = a - b;
                }
        }
    }

    int size() const { return n_; }

private:
    int n_;
    std::vector<int> rev_;
    std::vector<std::complex<double>> tw_;
};
} // namespace hvda::detail
