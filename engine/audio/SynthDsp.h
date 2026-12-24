#pragma once

// Small DSP helpers shared by the built-in synths (BuiltinSynth.cpp, DrumVoices.cpp). Real-time safe.

#include <cmath>
#include <cstdint>

namespace vibe::audio
{
/** PolyBLEP residual that removes most of the aliasing of a naive sawtooth step. */
[[nodiscard]] inline double polyBlep (double t, double dt) noexcept
{
    if (t < dt)
    {
        const auto x = t / dt;
        return x + x - x * x - 1.0;
    }
    if (t > 1.0 - dt)
    {
        const auto x = (t - 1.0) / dt;
        return x * x + x + x + 1.0;
    }
    return 0.0;
}

/** White noise in -1..1 (xorshift32; the state is never 0). */
[[nodiscard]] inline double nextNoise (std::uint32_t& state) noexcept
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<double> (state) / 2147483648.0 - 1.0;
}

/** A different noise for each note (splitmix-like), so the notes of a chord do not add up in phase. */
[[nodiscard]] inline std::uint32_t noiseSeed (std::uint64_t noteNumber) noexcept
{
    auto x = noteNumber * 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    return static_cast<std::uint32_t> (x >> 32) | 1u;
}

/** Values so small that only denormals are left to compute with. */
inline void flushTiny (double& state) noexcept
{
    if (std::abs (state) < 1.0e-20)
        state = 0.0;
}
} // namespace vibe::audio
