#include "vibe/audio/DrumVoices.h"

#include "SynthDsp.h"

#include <algorithm>
#include <cmath>

namespace vibe::audio
{
namespace
{
constexpr double pi = 3.1415926535897932384626433832795;
constexpr double twoPi = 2.0 * pi;
constexpr double butterworthQ = 0.70710678118654752;

/** A decay ends 60 dB below its start. */
constexpr double decayFloor = 0.001;

/** Filters stay below this part of the sample rate. */
constexpr double maxFrequencyRatio = 0.45;

/** Peak levels of the drums at velocity 127 and volume 0 dB, set with the analysis tools: together the default drums
    stay below full scale (DrumSynthTests.cpp), the kick is the loudest. */
constexpr double kickLevel = 0.36;
constexpr double kickClickLevel = 0.3;
constexpr double snareToneLevel = 0.26;
constexpr double snareNoiseLevel = 0.45;
constexpr double clapLevel = 0.72;
constexpr double hatMetalLevel = 0.85;
constexpr double hatNoiseLevel = 0.17;
constexpr double cymbalMetalLevel = 0.81;
constexpr double cymbalNoiseLevel = 0.145;
constexpr double tomLevel = 0.255;
constexpr double tomStickLevel = 0.21;

/** The square oscillators of a well-known analogue drum machine's hats, an octave up; the cymbal has its own set. */
constexpr std::array<double, DrumMetal::numPartials> hatPartialsHz{410.6, 608.8, 739.2, 1045.4, 1080.0, 1600.0};
constexpr std::array<double, DrumMetal::numPartials> cymbalPartialsHz{287.3, 371.9, 455.1, 562.7, 683.3, 819.5};

/** Loudness over velocity: 64 is 9 dB below 127. */
double velocityGain (double velocity) noexcept
{
    return velocity * std::sqrt (velocity);
}

/** 1 at full velocity, `softest` at the lowest: for what makes a hard hit brighter. */
double velocityShade (double velocity, double softest) noexcept
{
    return softest + (1.0 - softest) * velocity;
}

double semitoneRatio (double semitones) noexcept
{
    return std::exp2 (semitones / 12.0);
}
} // namespace

//==============================================================================
DrumEnvelope::DrumEnvelope (double decayMs, double sampleRate, double attackMs) noexcept
    : remaining (std::max<std::int64_t> (1, std::llround (decayMs / 1000.0 * sampleRate)))
{
    factor = std::exp (std::log (decayFloor) / static_cast<double> (remaining));
    if (const auto attackSamples = attackMs / 1000.0 * sampleRate; attackSamples > 1.0)
    {
        attack = 0.0;
        attackStep = 1.0 / attackSamples;
    }
}

double DrumEnvelope::next() noexcept
{
    if (remaining <= 0)
        return 0.0;
    --remaining;
    const auto value = (curve - decayFloor) / (1.0 - decayFloor) * attack;
    curve *= factor;
    attack = std::min (1.0, attack + attackStep);
    return std::max (0.0, value);
}

DrumFilter::DrumFilter (double hz, double q, double sampleRate) noexcept
    : k (1.0 / q)
{
    const auto g = std::tan (pi * std::min (hz, maxFrequencyRatio * sampleRate) / sampleRate);
    a1 = 1.0 / (1.0 + g * (g + k));
    a2 = g * a1;
    a3 = g * a2;
}

DrumFilter::Output DrumFilter::next (double input) noexcept
{
    // Topology-preserving-transform state-variable filter, as in BuiltinSynth.cpp.
    const auto v3 = input - state2;
    const auto v1 = a1 * state1 + a2 * v3;
    const auto v2 = state2 + a2 * state1 + a3 * v3;
    state1 = 2.0 * v1 - state1;
    state2 = 2.0 * v2 - state2;
    flushTiny (state1);
    flushTiny (state2);
    return {v2, k * v1, input - k * v1 - v2};
}

DrumNoise::DrumNoise (const DrumHit& hit) noexcept
    : state (hit.noiseSeed)
    , gain (std::sqrt (hit.sampleRate / 48000.0))
{
}

double DrumNoise::next() noexcept
{
    return gain * nextNoise (state);
}

DrumMetal::DrumMetal (const std::array<double, numPartials>& partialsHz, double tuneSemitones,
                      double sampleRate) noexcept
{
    const auto ratio = semitoneRatio (tuneSemitones);
    for (std::size_t i = 0; i < numPartials; ++i)
    {
        increment[i] = std::min (partialsHz[i] * ratio / sampleRate, maxFrequencyRatio);
        // Spread, so the partials do not all step up together at the start.
        phase[i] = static_cast<double> (i) / static_cast<double> (numPartials);
    }
}

double DrumMetal::next() noexcept
{
    double sum = 0.0;
    for (std::size_t i = 0; i < numPartials; ++i)
    {
        const auto t = phase[i];
        const auto opposite = t < 0.5 ? t + 0.5 : t - 0.5;
        sum += (t < 0.5 ? 1.0 : -1.0) + polyBlep (t, increment[i]) - polyBlep (opposite, increment[i]);
        phase[i] += increment[i];
        if (phase[i] >= 1.0)
            phase[i] -= 1.0;
    }
    return sum / static_cast<double> (numPartials);
}

DrumTone::DrumTone (double hz, double sweepSemitones, double sweepMs, double sampleRate) noexcept
    : sweep (sweepMs, sampleRate)
    , increment (hz / sampleRate)
    , sweepOctaves (sweepSemitones / 12.0)
{
}

double DrumTone::next() noexcept
{
    const auto value = std::sin (twoPi * phase);
    phase += std::min (maxFrequencyRatio,
                       sweep.finished() ? increment : increment * std::exp2 (sweepOctaves * sweep.next()));
    if (phase >= 1.0)
        phase -= 1.0;
    return value;
}

//==============================================================================
KickVoice::KickVoice (const KickSettings& settings, const DrumHit& hit) noexcept
    : tone (settings.tuneHz, settings.sweepSemitones * velocityShade (hit.velocity, 0.6), settings.pitchDecayMs,
            hit.sampleRate)
    , envelope (settings.decayMs, hit.sampleRate, 0.5)
    , noise (hit)
    , clickFilter (3000.0 * velocityShade (hit.velocity, 0.5), 0.8, hit.sampleRate)
    , clickEnvelope (12.0, hit.sampleRate, 0.1)
    , gain (velocityGain (hit.velocity))
    , clickGain (settings.attack * kickClickLevel * gain * velocityShade (hit.velocity, 0.4))
    , drive (6.0 * settings.drive * settings.drive)
    , driveScale (drive > 1.0e-3 ? 1.0 / std::tanh (drive) : 0.0)
{
}

double KickVoice::next() noexcept
{
    // The saturation follows the envelope, so the kick is dirty when it hits and rings out clean.
    auto body = tone.next() * envelope.next() * gain;
    if (driveScale > 0.0)
        body = std::tanh (drive * body) * driveScale;
    return kickLevel * body + clickGain * clickFilter.next (noise.next()).band * clickEnvelope.next();
}

SnareVoice::SnareVoice (const SnareSettings& settings, const DrumHit& hit) noexcept
    : lowMode (settings.tuneHz, 4.0, 30.0, hit.sampleRate)
    , highMode (settings.tuneHz * 1.78, 4.0, 30.0, hit.sampleRate)
    , toneEnvelope (settings.toneDecayMs, hit.sampleRate, 0.3)
    , noise (hit)
    , highPass (900.0, butterworthQ, hit.sampleRate)
    , lowPass (settings.brightnessHz * velocityShade (hit.velocity, 0.5), butterworthQ, hit.sampleRate)
    , noiseEnvelope (settings.noiseDecayMs, hit.sampleRate, 0.3)
    , snapEnvelope (30.0, hit.sampleRate)
    , toneGain (snareToneLevel * std::sqrt (1.0 - settings.noise) * velocityGain (hit.velocity))
    , noiseGain (snareNoiseLevel * std::sqrt (settings.noise) * velocityGain (hit.velocity))
{
}

double SnareVoice::next() noexcept
{
    const auto tone = (0.65 * lowMode.next() + 0.35 * highMode.next()) * toneEnvelope.next();
    const auto wires = lowPass.next (highPass.next (noise.next()).high).low * noiseEnvelope.next();
    // Upside down, so that the attack does not add up with the kick's.
    return -(toneGain * tone + noiseGain * wires * (0.6 + 0.4 * snapEnvelope.next()));
}

ClapVoice::ClapVoice (const ClapSettings& settings, const DrumHit& hit) noexcept
    : noise (hit)
    , band (settings.toneHz * velocityShade (hit.velocity, 0.8), 1.4, hit.sampleRate)
    , highPass (settings.toneHz * 0.5, butterworthQ, hit.sampleRate)
    , lastEnvelope (settings.decayMs, hit.sampleRate, 0.5)
    , shortEnvelope (settings.spreadMs, hit.sampleRate, 0.5)
    , burstSamples (std::max<std::int64_t> (1, std::llround (settings.spreadMs / 1000.0 * hit.sampleRate)))
    , gain (clapLevel * velocityGain (hit.velocity))
{
    envelope = shortEnvelope;
    samplesToNextBurst = burstSamples;
}

double ClapVoice::next() noexcept
{
    if (burstsLeft > 0 && samplesToNextBurst-- == 0)
    {
        --burstsLeft;
        envelope = burstsLeft > 0 ? shortEnvelope : lastEnvelope;
        samplesToNextBurst = burstSamples - 1;
    }
    return gain * highPass.next (band.next (noise.next()).band).high * envelope.next();
}

HatVoice::HatVoice (const MetalSettings& settings, const DrumHit& hit) noexcept
    : metal (hatPartialsHz, settings.tuneSemitones, hit.sampleRate)
    , noise (hit)
    , lowPass (17000.0 * velocityShade (hit.velocity, 0.6), butterworthQ, hit.sampleRate)
    , envelope (settings.decayMs, hit.sampleRate, 0.2)
    , metalGain (hatMetalLevel * std::sqrt (settings.metal) * velocityGain (hit.velocity))
    , noiseGain (hatNoiseLevel * std::sqrt (1.0 - settings.metal) * velocityGain (hit.velocity))
{
    highPass.fill (DrumFilter (settings.toneHz, butterworthQ, hit.sampleRate));
}

double HatVoice::next() noexcept
{
    const auto source = metalGain * metal.next() + noiseGain * noise.next();
    return lowPass.next (highPass[1].next (highPass[0].next (source).high).high).low * envelope.next();
}

CymbalVoice::CymbalVoice (const MetalSettings& settings, const DrumHit& hit) noexcept
    : metal (cymbalPartialsHz, settings.tuneSemitones, hit.sampleRate)
    , noise (hit)
    , split (settings.toneHz * 2.0, butterworthQ, hit.sampleRate)
    , lowPass (16000.0 * velocityShade (hit.velocity, 0.6), butterworthQ, hit.sampleRate)
    , bodyEnvelope (settings.decayMs, hit.sampleRate, 1.0)
    , brightEnvelope (settings.decayMs * 0.6, hit.sampleRate, 0.3)
    , metalGain (cymbalMetalLevel * std::sqrt (settings.metal) * velocityGain (hit.velocity))
    , noiseGain (cymbalNoiseLevel * std::sqrt (1.0 - settings.metal) * velocityGain (hit.velocity))
{
    highPass.fill (DrumFilter (settings.toneHz, butterworthQ, hit.sampleRate));
}

double CymbalVoice::next() noexcept
{
    const auto source = metalGain * metal.next() + noiseGain * noise.next();
    const auto bands = split.next (lowPass.next (highPass[1].next (highPass[0].next (source).high).high).low);
    return (bands.low + bands.band) * bodyEnvelope.next() + bands.high * brightEnvelope.next();
}

TomVoice::TomVoice (const TomSettings& settings, const DrumHit& hit) noexcept
    : lowMode (settings.tuneHz, settings.sweepSemitones * velocityShade (hit.velocity, 0.5), 180.0, hit.sampleRate)
    , highMode (settings.tuneHz * 1.59, settings.sweepSemitones * velocityShade (hit.velocity, 0.5), 180.0,
                hit.sampleRate)
    , envelope (settings.decayMs, hit.sampleRate, 0.5)
    , highModeEnvelope (settings.decayMs * 0.4, hit.sampleRate, 0.5)
    , noise (hit)
    , stickFilter (1800.0 * velocityShade (hit.velocity, 0.5), 0.8, hit.sampleRate)
    , stickEnvelope (25.0, hit.sampleRate, 0.1)
    , gain (tomLevel * (settings.inverted ? -1.0 : 1.0) * velocityGain (hit.velocity))
    , stickGain (settings.attack * tomStickLevel * velocityGain (hit.velocity) * velocityShade (hit.velocity, 0.4))
{
}

double TomVoice::next() noexcept
{
    const auto body = 0.8 * lowMode.next() * envelope.next() + 0.2 * highMode.next() * highModeEnvelope.next();
    return gain * body + stickGain * stickFilter.next (noise.next()).band * stickEnvelope.next();
}
} // namespace vibe::audio
