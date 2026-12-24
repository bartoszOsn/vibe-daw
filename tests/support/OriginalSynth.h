#pragma once

// T-128: the DSP of the built-in synth as it was before it got parameters, copied unchanged from
// engine/audio/BuiltinSynth.cpp (develop 01bad39). The synth at its defaults must equal it bit for bit, so old
// projects keep their sound. Do not change it.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace vibe::test
{
class OriginalSynth final
{
public:
    explicit OriginalSynth (double sampleRate)
        : currentRate (sampleRate)
    {
        attackStep = 1.0 / std::max (1.0, attackSeconds * currentRate);
        decayStep = (1.0 - sustainLevel) / std::max (1.0, decaySeconds * currentRate);
        releaseSamples = std::max (1.0, releaseSeconds * currentRate);

        const auto cutoff = std::min (filterCutoffHz, 0.45 * currentRate);
        const auto g = std::tan (pi * cutoff / currentRate);
        const auto k = std::sqrt (2.0);
        filterA1 = 1.0 / (1.0 + g * (g + k));
        filterA2 = g * filterA1;
        filterA3 = g * filterA2;
    }

    /** The next sample of all voices, summed in float as the synth did. */
    float next() noexcept
    {
        float sum = 0.0f;
        for (auto& voice : voices)
            if (voice.stage != Stage::idle)
                sum += static_cast<float> (nextSample (voice));
        return sum;
    }

    void startNote (int note, float velocity) noexcept
    {
        // A free voice, else the oldest one (deterministic: by start order, ties impossible).
        auto* target = &voices.front();
        for (auto& voice : voices)
        {
            if (voice.stage == Stage::idle)
            {
                target = &voice;
                break;
            }
            if (voice.startOrder < target->startOrder)
                target = &voice;
        }

        Voice voice;
        voice.stage = Stage::attack;
        voice.note = note;
        voice.held = true;
        voice.startOrder = ++noteCounter;
        voice.gain = maxVoiceGain * std::clamp (static_cast<double> (velocity), 0.0, 1.0);
        voice.phaseIncrement = std::min (noteToHz (note), 0.45 * currentRate) / currentRate;
        *target = voice;
    }

    void releaseNote (int note) noexcept
    {
        for (auto& voice : voices)
        {
            if (voice.stage != Stage::idle && voice.stage != Stage::release && voice.held && voice.note == note)
            {
                voice.held = false;
                voice.stage = Stage::release;
                voice.releaseStep = voice.level / releaseSamples;
            }
        }
    }

    void releaseAll() noexcept
    {
        for (auto& voice : voices)
        {
            if (voice.stage != Stage::idle && voice.stage != Stage::release)
            {
                voice.held = false;
                voice.stage = Stage::release;
                voice.releaseStep = voice.level / releaseSamples;
            }
        }
    }

private:
    static constexpr int maxVoices = 16;
    static constexpr double attackSeconds = 0.005;
    static constexpr double decaySeconds = 0.25;
    static constexpr double sustainLevel = 0.7;
    static constexpr double releaseSeconds = 0.15;
    static constexpr double filterCutoffHz = 3000.0;
    static constexpr double pi = 3.1415926535897932384626433832795;
    static constexpr double twoPi = 6.283185307179586476925286766559;
    static constexpr double maxVoiceGain = 0.5;

    enum class Stage
    {
        idle,
        attack,
        decay,
        sustain,
        release
    };

    struct Voice
    {
        Stage stage = Stage::idle;
        int note = -1;
        bool held = false;
        std::uint64_t startOrder = 0;
        double gain = 0.0;
        double phase = 0.0;
        double phaseIncrement = 0.0;
        double level = 0.0;
        double releaseStep = 0.0;
        double filterIc1 = 0.0;
        double filterIc2 = 0.0;
    };

    /** PolyBLEP residual that removes most of the aliasing of a naive sawtooth step. */
    static double polyBlep (double t, double dt) noexcept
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

    double nextSample (Voice& voice) noexcept
    {
        switch (voice.stage)
        {
        case Stage::idle:
            return 0.0;
        case Stage::attack:
            voice.level += attackStep;
            if (voice.level >= 1.0)
            {
                voice.level = 1.0;
                voice.stage = Stage::decay;
            }
            break;
        case Stage::decay:
            voice.level -= decayStep;
            if (voice.level <= sustainLevel)
            {
                voice.level = sustainLevel;
                voice.stage = Stage::sustain;
            }
            break;
        case Stage::sustain:
            break;
        case Stage::release:
            voice.level -= voice.releaseStep;
            if (voice.level <= 0.0)
            {
                voice = Voice{};
                return 0.0;
            }
            break;
        }

        const auto t = voice.phase;
        const auto dt = voice.phaseIncrement;
        const auto saw = 2.0 * t - 1.0 - polyBlep (t, dt);
        const auto sine = std::sin (twoPi * t);
        const auto oscillator = 0.6 * saw + 0.4 * sine;

        voice.phase += dt;
        if (voice.phase >= 1.0)
            voice.phase -= 1.0;

        const auto v3 = oscillator - voice.filterIc2;
        const auto v1 = filterA1 * voice.filterIc1 + filterA2 * v3;
        const auto v2 = voice.filterIc2 + filterA2 * voice.filterIc1 + filterA3 * v3;
        voice.filterIc1 = 2.0 * v1 - voice.filterIc1;
        voice.filterIc2 = 2.0 * v2 - voice.filterIc2;

        return v2 * voice.gain * voice.level;
    }

    static double noteToHz (int note) noexcept { return 440.0 * std::pow (2.0, (note - 69) / 12.0); }

    std::array<Voice, maxVoices> voices{};
    std::uint64_t noteCounter = 0;
    double currentRate = 0.0;
    double attackStep = 0.0;
    double decayStep = 0.0;
    double releaseSamples = 1.0;
    double filterA1 = 0.0;
    double filterA2 = 0.0;
    double filterA3 = 0.0;
};
} // namespace vibe::test
