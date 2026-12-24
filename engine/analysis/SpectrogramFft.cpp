// T-109: derived from the JUCE framework, juce_dsp/frequency/juce_FFT.cpp (FFTFallback forward transform),
// JUCE 8 at the pinned commit 19edd538:
//
//     This file is part of the JUCE framework.
//     Copyright (c) Raw Material Software Limited
//
// JUCE is offered under the JUCE licence or the GNU Affero General Public License v3 (AGPLv3); this project uses
// JUCE under AGPLv3 (docs/DECISIONS.md, ADR-001), and this file is distributed under the AGPLv3 as well. Combining
// it with the rest of the project (GPLv3) is permitted by section 13 of both licences.
//
// Changes: ported to plain float arithmetic on raw arrays. Keep the operation order identical to the original: the
// spectrogram's output must not change, and the unit test compares the two engines bit for bit.

#include "vibe/analysis/SpectrogramFft.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <numbers>

namespace vibe::analysis
{
SpectrogramFft::SpectrogramFft (int order)
    : size_ (1 << std::clamp (order, 1, 20))
{
    static_assert (sizeof (Complex) == 2 * sizeof (float));
    const auto n = size_;
    twiddles_.resize (static_cast<std::size_t> (n));
    auto* tw = twiddles_.data();
    const auto inverseFactor = -2.0 * std::numbers::pi / static_cast<double> (n);
    if (n <= 4)
    {
        for (int i = 0; i < n; ++i)
        {
            const auto phase = i * inverseFactor;
            tw[i] = {static_cast<float> (std::cos (phase)), static_cast<float> (std::sin (phase))};
        }
    }
    else
    {
        for (int i = 0; i < n / 4; ++i)
        {
            const auto phase = i * inverseFactor;
            tw[i] = {static_cast<float> (std::cos (phase)), static_cast<float> (std::sin (phase))};
        }
        for (int i = n / 4; i < n / 2; ++i)
        {
            const auto other = tw[i - n / 4];
            tw[i] = {other.im, -other.re};
        }
        tw[n / 2] = {-1.0f, 0.0f};
        for (int i = n / 2; i < n; ++i)
        {
            const auto other = tw[n / 2 - (i - n / 2)];
            tw[i] = {other.re, -other.im};
        }
    }

    // Factorisation as in JUCE: radix 4 while possible, then 2 (sizes are powers of two).
    const auto root = static_cast<int> (std::sqrt (static_cast<double> (n)));
    int divisor = 4;
    int remaining = n;
    factors_.resize (32);
    for (auto& factor : factors_)
    {
        while ((remaining % divisor) != 0)
        {
            if (divisor == 2)
                divisor = 3;
            else if (divisor == 4)
                divisor = 2;
            else
                divisor += 2;
            if (divisor > root)
                divisor = remaining;
        }
        remaining /= divisor;
        assert (divisor == 1 || divisor == 2 || divisor == 4);
        factor = {divisor, remaining};
    }

    scratch_.resize (2 * static_cast<std::size_t> (n));
}

void SpectrogramFft::performRealOnlyForwardTransform (float* data) noexcept
{
    const auto n = static_cast<std::size_t> (size_);
    auto* input = scratch_.data();
    auto* output = input + n;
    for (std::size_t i = 0; i < n; ++i)
        input[i] = {data[i], 0.0f};
    perform (input, output, 1, factors_.data());
    std::memcpy (data, output, n * sizeof (Complex));
}

void SpectrogramFft::performForwardTransform (float* data) noexcept
{
    const auto n = static_cast<std::size_t> (size_);
    auto* input = scratch_.data();
    std::memcpy (input, data, n * sizeof (Complex));
    perform (input, input + n, 1, factors_.data());
    std::memcpy (data, input + n, n * sizeof (Complex));
}

void SpectrogramFft::perform (const Complex* input, Complex* output, int stride, const Factor* factors) const noexcept
{
    const auto factor = *factors++;
    auto* const originalOutput = output;
    const auto* const outputEnd = output + factor.radix * factor.length;

    if (stride == 1 && factor.radix <= 5)
    {
        for (int i = 0; i < factor.radix; ++i)
            perform (input + stride * i, output + i * factor.length, stride * factor.radix, factors);
    }
    else if (factor.length == 1)
    {
        do
        {
            *output++ = *input;
            input += stride;
        } while (output < outputEnd);
    }
    else
    {
        do
        {
            perform (input, output, stride * factor.radix, factors);
            input += stride;
            output += factor.length;
        } while (output < outputEnd);
    }

    if (factor.radix == 2)
        butterfly2 (originalOutput, stride, factor.length);
    else if (factor.radix == 4)
        butterfly4 (originalOutput, stride, factor.length);
    // Radix 1 is the identity; other radices do not occur for power-of-two sizes.
}

void SpectrogramFft::butterfly2 (Complex* data, int stride, int length) const noexcept
{
    auto* dataEnd = data + length;
    const auto* tw = twiddles_.data();
    for (int i = length; --i >= 0;)
    {
        // s = *dataEnd * *tw
        const auto sre = dataEnd->re * tw->re - dataEnd->im * tw->im;
        const auto sim = dataEnd->re * tw->im + dataEnd->im * tw->re;
        tw += stride;
        dataEnd->re = data->re - sre;
        dataEnd->im = data->im - sim;
        ++dataEnd;
        data->re += sre;
        data->im += sim;
        ++data;
    }
}

void SpectrogramFft::butterfly4 (Complex* data, int stride, int length) const noexcept
{
    const auto lengthX2 = length * 2;
    const auto lengthX3 = length * 3;
    const auto strideX2 = stride * 2;
    const auto strideX3 = stride * 3;
    const auto* twiddle1 = twiddles_.data();
    const auto* twiddle2 = twiddle1;
    const auto* twiddle3 = twiddle1;

    for (int i = length; --i >= 0;)
    {
        const auto& a = data[length];
        const auto& b = data[lengthX2];
        const auto& c = data[lengthX3];
        const auto s0re = a.re * twiddle1->re - a.im * twiddle1->im;
        const auto s0im = a.re * twiddle1->im + a.im * twiddle1->re;
        const auto s1re = b.re * twiddle2->re - b.im * twiddle2->im;
        const auto s1im = b.re * twiddle2->im + b.im * twiddle2->re;
        const auto s2re = c.re * twiddle3->re - c.im * twiddle3->im;
        const auto s2im = c.re * twiddle3->im + c.im * twiddle3->re;
        const auto s3re = s0re + s2re;
        const auto s3im = s0im + s2im;
        const auto s4re = s0re - s2re;
        const auto s4im = s0im - s2im;
        const auto s5re = data->re - s1re;
        const auto s5im = data->im - s1im;

        data->re += s1re;
        data->im += s1im;
        data[lengthX2].re = data->re - s3re;
        data[lengthX2].im = data->im - s3im;
        twiddle1 += stride;
        twiddle2 += strideX2;
        twiddle3 += strideX3;
        data->re += s3re;
        data->im += s3im;

        data[length] = {s5re + s4im, s5im - s4re};
        data[lengthX3] = {s5re - s4im, s5im + s4re};

        ++data;
    }
}
} // namespace vibe::analysis
