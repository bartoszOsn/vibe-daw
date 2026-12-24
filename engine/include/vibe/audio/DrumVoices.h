#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <variant>

namespace vibe::audio
{
/**
    The sounds of the drum synth (T-144): one hit of one drum as a stream of mono samples. No plugin, no parameters
    objects, no global state, so a hit can be rendered on the audio thread and for a picture alike.

    A voice is made from the settings of its drum, which it keeps for its whole life, and a DrumHit. It starts and ends
    at 0 and has a fixed length: the longest decay. A decay time is the time until the sound has faded by 60 dB and
    stops (exponential, shifted so that it ends at exactly 0). The same settings and hit give the same samples; at
    another sample rate the same sound.

    All functions are real-time safe: no allocation, locks or I/O.
*/

/** How a drum is hit. */
struct DrumHit
{
    double velocity = 1.0;       ///< 0..1; softer hits are quieter and duller
    std::uint32_t noiseSeed = 1; ///< not 0
    double sampleRate = 48000.0;
};

struct KickSettings
{
    double tuneHz = 0.0;       ///< pitch the sweep ends on
    double sweepSemitones = 0; ///< how far above it the hit starts
    double pitchDecayMs = 0.0;
    double decayMs = 0.0;
    double attack = 0.0; ///< level of the click, 0..1
    double drive = 0.0;  ///< 0 (clean) .. 1
};

struct SnareSettings
{
    double tuneHz = 0.0;
    double toneDecayMs = 0.0;
    double noise = 0.0; ///< 0 (only tone) .. 1 (only noise)
    double noiseDecayMs = 0.0;
    double brightnessHz = 0.0; ///< low-pass of the noise
};

struct ClapSettings
{
    double toneHz = 0.0;   ///< centre of the noise band
    double spreadMs = 0.0; ///< time between the claps
    double decayMs = 0.0;  ///< of the last clap
};

/** Closed and open hi-hat, cymbal. */
struct MetalSettings
{
    double tuneSemitones = 0.0;
    double decayMs = 0.0;
    double toneHz = 0.0; ///< high-pass
    double metal = 0.0;  ///< 0 (only noise) .. 1 (only metallic partials)
};

struct TomSettings
{
    double tuneHz = 0.0;
    double sweepSemitones = 0.0;
    double decayMs = 0.0;
    double attack = 0.0;   ///< level of the stick, 0..1
    bool inverted = false; ///< upside down: drums hit together then peak lower
};

/** A decay from 1 to exactly 0 after the given time, with an optional linear attack. */
class DrumEnvelope
{
public:
    DrumEnvelope() = default;
    DrumEnvelope (double decayMs, double sampleRate, double attackMs = 0.0) noexcept;

    [[nodiscard]] double next() noexcept;
    [[nodiscard]] bool finished() const noexcept { return remaining <= 0; }

private:
    double curve = 1.0;
    double factor = 0.0;
    double attack = 1.0;
    double attackStep = 0.0;
    std::int64_t remaining = 0;
};

/** State-variable filter (12 dB per octave) with a fixed cutoff. */
class DrumFilter
{
public:
    struct Output
    {
        double low = 0.0;
        double band = 0.0; ///< gain 1 at the centre
        double high = 0.0;
    };

    DrumFilter() = default;
    DrumFilter (double hz, double q, double sampleRate) noexcept;

    [[nodiscard]] Output next (double input) noexcept;

private:
    double k = 1.0;
    double a1 = 0.0;
    double a2 = 0.0;
    double a3 = 0.0;
    double state1 = 0.0;
    double state2 = 0.0;
};

/** White noise with the same loudness per Hz at every sample rate. */
class DrumNoise
{
public:
    DrumNoise() = default;
    explicit DrumNoise (const DrumHit& hit) noexcept;

    [[nodiscard]] double next() noexcept;

private:
    std::uint32_t state = 1;
    double gain = 1.0;
};

/** Six band-limited square waves at inharmonic pitches: the metal of hats and cymbals. */
class DrumMetal
{
public:
    static constexpr std::size_t numPartials = 6;

    DrumMetal() = default;
    DrumMetal (const std::array<double, numPartials>& partialsHz, double tuneSemitones, double sampleRate) noexcept;

    [[nodiscard]] double next() noexcept;

private:
    std::array<double, numPartials> phase{};
    std::array<double, numPartials> increment{};
};

/** A sine whose pitch falls to its end pitch, so it can drop without a step. */
class DrumTone
{
public:
    DrumTone() = default;
    DrumTone (double hz, double sweepSemitones, double sweepMs, double sampleRate) noexcept;

    [[nodiscard]] double next() noexcept;

private:
    DrumEnvelope sweep;
    double increment = 0.0;
    double sweepOctaves = 0.0;
    double phase = 0.0;
};

/** A sine with a falling pitch, driven into saturation, and a click of noise. */
class KickVoice
{
public:
    KickVoice (const KickSettings& settings, const DrumHit& hit) noexcept;
    [[nodiscard]] double next() noexcept;
    [[nodiscard]] bool finished() const noexcept { return envelope.finished() && clickEnvelope.finished(); }

private:
    DrumTone tone;
    DrumEnvelope envelope;
    DrumNoise noise;
    DrumFilter clickFilter;
    DrumEnvelope clickEnvelope;
    double gain = 0.0;
    double clickGain = 0.0;
    double drive = 0.0;
    double driveScale = 1.0;
};

/** Two sines (the modes of the head) and band-limited noise (the wires). */
class SnareVoice
{
public:
    SnareVoice (const SnareSettings& settings, const DrumHit& hit) noexcept;
    [[nodiscard]] double next() noexcept;
    [[nodiscard]] bool finished() const noexcept { return toneEnvelope.finished() && noiseEnvelope.finished(); }

private:
    DrumTone lowMode;
    DrumTone highMode;
    DrumEnvelope toneEnvelope;
    DrumNoise noise;
    DrumFilter highPass;
    DrumFilter lowPass;
    DrumEnvelope noiseEnvelope;
    DrumEnvelope snapEnvelope;
    double toneGain = 0.0;
    double noiseGain = 0.0;
};

/** Noise around one frequency in three short bursts and a last one that rings out. */
class ClapVoice
{
public:
    ClapVoice (const ClapSettings& settings, const DrumHit& hit) noexcept;
    [[nodiscard]] double next() noexcept;
    [[nodiscard]] bool finished() const noexcept { return burstsLeft == 0 && envelope.finished(); }

private:
    static constexpr int numShortBursts = 3;

    DrumNoise noise;
    DrumFilter band;
    DrumFilter highPass;
    DrumEnvelope envelope;
    DrumEnvelope lastEnvelope;
    DrumEnvelope shortEnvelope;
    std::int64_t burstSamples = 1;
    std::int64_t samplesToNextBurst = 0;
    int burstsLeft = numShortBursts;
    double gain = 0.0;
};

/** Metallic partials and noise through a steep high-pass. */
class HatVoice
{
public:
    HatVoice (const MetalSettings& settings, const DrumHit& hit) noexcept;
    [[nodiscard]] double next() noexcept;
    [[nodiscard]] bool finished() const noexcept { return envelope.finished(); }

private:
    DrumMetal metal;
    DrumNoise noise;
    std::array<DrumFilter, 2> highPass;
    DrumFilter lowPass;
    DrumEnvelope envelope;
    double metalGain = 0.0;
    double noiseGain = 0.0;
};

/** As the hi-hat with lower partials, in two bands: the bright one fades first. */
class CymbalVoice
{
public:
    CymbalVoice (const MetalSettings& settings, const DrumHit& hit) noexcept;
    [[nodiscard]] double next() noexcept;
    [[nodiscard]] bool finished() const noexcept { return bodyEnvelope.finished(); }

private:
    DrumMetal metal;
    DrumNoise noise;
    std::array<DrumFilter, 2> highPass;
    DrumFilter split;
    DrumFilter lowPass;
    DrumEnvelope bodyEnvelope;
    DrumEnvelope brightEnvelope;
    double metalGain = 0.0;
    double noiseGain = 0.0;
};

/** Two sines with a falling pitch (the second mode fades sooner) and a short noise for the stick. */
class TomVoice
{
public:
    TomVoice (const TomSettings& settings, const DrumHit& hit) noexcept;
    [[nodiscard]] double next() noexcept;
    [[nodiscard]] bool finished() const noexcept { return envelope.finished() && stickEnvelope.finished(); }

private:
    DrumTone lowMode;
    DrumTone highMode;
    DrumEnvelope envelope;
    DrumEnvelope highModeEnvelope;
    DrumNoise noise;
    DrumFilter stickFilter;
    DrumEnvelope stickEnvelope;
    double gain = 0.0;
    double stickGain = 0.0;
};

/** One hit of any drum; std::monostate = none. */
using DrumVoice = std::variant<std::monostate, KickVoice, SnareVoice, ClapVoice, HatVoice, CymbalVoice, TomVoice>;
} // namespace vibe::audio
