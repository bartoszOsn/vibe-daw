#pragma once

#include <cstddef>
#include <vector>

namespace vibe::analysis
{
/**
    Forward FFT used by the spectrogram (T-109) and the live spectrum (T-127).

    It performs exactly the arithmetic of JUCE's portable fallback engine (juce::dsp::FFT on Windows and Linux,
    radix-4/2 decimation in time with the same twiddle table and the same operation order), so its output is
    bit-identical to juce::dsp::FFT::performRealOnlyForwardTransform() there. It exists because the JUCE engine does
    every complex operation through std::complex calls, which an MSVC Debug build does not inline: the spectrogram
    ran several times slower there. Plain float arithmetic on raw arrays is fast in every build configuration and
    gives the same result on every platform (macOS would otherwise use vDSP).

    Not thread-safe: each instance owns its scratch memory. Construction allocates; transforms do not.
*/
class SpectrogramFft
{
public:
    /** Transform size 2^order; order is clamped to 1..20. */
    explicit SpectrogramFft (int order);

    [[nodiscard]] int size() const noexcept { return size_; }

    /** Same contract as juce::dsp::FFT::performRealOnlyForwardTransform(): `data` holds 2 * size() floats, the first
        size() are the real input; on return it holds size() complex bins as interleaved (re, im) pairs. */
    void performRealOnlyForwardTransform (float* data) noexcept;

    /** T-127: `data` holds size() complex numbers as interleaved (re, im) pairs, replaced by their transform. */
    void performForwardTransform (float* data) noexcept;

private:
    struct Complex
    {
        float re;
        float im;
    };
    struct Factor
    {
        int radix;
        int length;
    };

    void perform (const Complex* input, Complex* output, int stride, const Factor* factors) const noexcept;
    void butterfly2 (Complex* data, int stride, int length) const noexcept;
    void butterfly4 (Complex* data, int stride, int length) const noexcept;

    int size_;
    std::vector<Complex> twiddles_;
    std::vector<Factor> factors_;
    std::vector<Complex> scratch_;
};
} // namespace vibe::analysis
