#pragma once

#include "vibe/audio/BuiltinParameters.h"

#include <tracktion_engine/tracktion_engine.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace vibe::audio
{
// clang-format off
/**
    The default built-in instrument "synth" (T-017, editable since T-128): a polyphonic subtractive synth.

    Signal path of a voice: (oscillator 1 * level + oscillator 2 * level + noise * level) -> filter -> amp envelope *
    velocity (linear; velocity 127 = half scale) -> output level. Both output channels carry the same signal. 16
    voices; when all are busy the oldest is stolen.

    | Parameters                       | Meaning                                                                       |
    |----------------------------------|-------------------------------------------------------------------------------|
    | level                            | output level, dB (T-041)                                                      |
    | osc1Waveform, osc2Waveform       | SynthWaveform                                                                 |
    | osc1Octave, osc2Octave           | whole octaves, -3..3                                                          |
    | osc1Detune, osc2Detune           | cents, -100..100                                                              |
    | osc1Level, osc2Level, noiseLevel | linear amplitude, %                                                           |
    | filterType                       | SynthFilterType; 12 dB/oct state-variable filter                              |
    | filterCutoff, filterResonance    | Hz; Q as in the "filter" effect (0.707 = no peak). Low- and high-pass have gain Q at the cutoff, the band-pass 1 |
    | filterEnvAmount                  | octaves the filter envelope moves the cutoff at its peak (negative: down)     |
    | ampEnvAttack .. ampEnvRelease    | linear ADSR of the level; times in ms, sustain in %                           |
    | filterEnvAttack .. filterEnvRelease | linear ADSR that moves the cutoff                                          |

    Envelopes: attack 0 -> 1, decay 1 -> sustain and release from the level at note-off -> 0 each take their set time. A
    note-off during the attack releases from the level reached so far. The amp envelope ends the voice.

    Defaults (all but `level` as in the table in BuiltinSynth.cpp): the sound of the synth before T-128, 0.6 saw + 0.4
    sine, 3 kHz Butterworth low-pass, 5 ms / 250 ms / 70 % / 150 ms, bit for bit (SynthTests.cpp compares with a copy of
    it). This is why a stolen voice still stops at once while every parameter except `level` is at its default; with
    any other sound it fades out in stealFadeSeconds.

    Oscillators: polyBLEP saw and square, polyBLAMP triangle, so steps and corners alias little. Phases start at 0 with
    each note. The noise is a xorshift generator per voice, seeded from the number of the note since the last reset.

    Changing parameters while notes sound: levels, sustain, resonance, envelope amount and cutoff ramp over
    smoothingSeconds, waveforms and filter types cross-fade over the same time, pitch changes keep the phase, envelope
    times change the slope from there on. The filter's coefficients follow the envelope every filterUpdateSamples of the
    voice, with a ramp in between, so a render with fixed parameters does not depend on the block size.

    Determinism (golden renders, ADR-016): the output depends only on the MIDI input, the parameters and the sample
    rate; all voices and ramps are cleared when the plugin is (re)initialised. Tracktion's 4OSC was not used because its
    oscillators start each note at a random phase, so its renders differ run to run.

    MIDI handling is sample accurate: the block is split at each event's timestamp. Note on (velocity > 0)
    starts a voice, note off releases every held voice of that note, all-notes-off / all-sound-off and
    Tracktion's isAllNotesOff flag release all voices. Bypass and mute end them (SkippedBlocks.h).

    Registered with Tracktion's PluginManager as a built-in type (EngineHost); the Edit stores it as a PLUGIN with type
    xmlTypeName. Parameters are state properties (BuiltinParameters.h).

    Threading: voices are only touched on the audio (or render) thread inside applyToBuffer(); initialise(),
    reset() and midiPanic() only set an atomic flag that the next applyToBuffer() call acts on. applyToBuffer()
    does not allocate, lock, log or do I/O.
*/
// clang-format on

/** Values of osc1Waveform and osc2Waveform. */
enum class SynthWaveform : std::uint8_t
{
    sine,
    triangle,
    saw,
    square
};

/** Values of filterType. */
enum class SynthFilterType : std::uint8_t
{
    lowPass,
    highPass,
    bandPass
};

class BuiltinSynthPlugin final : public BuiltinParameterPlugin
{
public:
    explicit BuiltinSynthPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinSynthPlugin() override;

    BuiltinSynthPlugin (const BuiltinSynthPlugin&) = delete;
    BuiltinSynthPlugin& operator= (const BuiltinSynthPlugin&) = delete;

    /** Plugin type stored in the Edit ("vibeSynth"). */
    static const char* xmlTypeName;
    static const char* getPluginName() { return "Synth"; }

    static constexpr int maxVoices = 16;
    static constexpr double smoothingSeconds = 0.02;
    static constexpr double stealFadeSeconds = 0.005;
    static constexpr int filterUpdateSamples = 16;

    /** Index of each parameter in the spec table (value(), parameter()). */
    enum Parameter : std::size_t
    {
        level,
        osc1Waveform,
        osc1Octave,
        osc1Detune,
        osc1Level,
        osc2Waveform,
        osc2Octave,
        osc2Detune,
        osc2Level,
        noiseLevel,
        filterType,
        filterCutoff,
        filterResonance,
        filterEnvAmount,
        ampEnvAttack,
        ampEnvDecay,
        ampEnvSustain,
        ampEnvRelease,
        filterEnvAttack,
        filterEnvDecay,
        filterEnvSustain,
        filterEnvRelease,
        numParameters
    };

    /** State property of the output level in dB ("vibeLevelDb"). */
    [[nodiscard]] static const juce::Identifier& levelDbProperty();

    juce::String getPluginType() override { return xmlTypeName; }

    bool takesMidiInput() override { return true; }
    bool takesAudioInput() override { return false; }
    bool isSynth() override { return true; }
    bool producesAudioWhenNoAudioInput() override { return true; }
    int getNumOutputChannelsGivenInputs (int) override { return 2; }
    /** The amp envelope's release. */
    double getTailLength() const override;

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override;
    void reset() override;
    void midiPanic() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;

private:
    static constexpr std::size_t numOscillators = 2;
    static constexpr std::size_t numWaveforms = 4;
    static constexpr std::size_t numFilterTypes = 3;
    static constexpr int maxFrames = 64;

    enum class Stage : std::uint8_t
    {
        idle,
        attack,
        decay,
        sustain,
        release
    };

    /** Slopes of an envelope, from its parameters. */
    struct EnvelopeTimes
    {
        double attackStep = 0.0;
        double decayStep = 0.0;
        double releaseSamples = 1.0;
    };

    struct Envelope
    {
        Stage stage = Stage::idle;
        double level = 0.0;
        double releaseFrom = 0.0; ///< level at note-off
        double releaseStep = 0.0;

        void release() noexcept;
        /** One sample. Returns false when the release has ended. */
        bool advance (const EnvelopeTimes& times, double sustainLevel) noexcept;
    };

    struct Voice
    {
        Envelope amp; ///< idle = the voice is free
        Envelope filterEnv;
        int note = -1;
        std::uint64_t startOrder = 0;
        double gain = 0.0;
        double frequency = 0.0; ///< of the note, without octave and detune
        std::array<double, numOscillators> phase{};
        std::array<double, numOscillators> phaseIncrement{};
        std::uint32_t noise = 1;

        // Filter (coefficients for the current g and k).
        double cutoffHz = 0.0; ///< that gTarget belongs to; 0 = not set yet
        double g = 0.0;
        double gStep = 0.0;
        double gTarget = 0.0;
        double k = 0.0;
        double a1 = 0.0;
        double a2 = 0.0;
        double a3 = 0.0;
        double ic1 = 0.0;
        double ic2 = 0.0;
        int samplesToFilterUpdate = 0;
        bool coefficientsValid = false;

        double fade = 1.0; ///< of a stolen voice
    };

    /** The smoothed parameters of one sample, shared by all voices. */
    struct Frame
    {
        std::array<std::array<double, numWaveforms>, numOscillators> waveforms{}; ///< cross-fade weights
        std::array<double, numOscillators> oscLevel{};
        double noiseLevel = 0.0;
        std::array<double, numFilterTypes> filterTypes{}; ///< cross-fade weights
        double cutoffHz = 0.0;
        double k = 0.0; ///< damping, 1 / Q
        double envAmount = 0.0;
        double ampSustain = 0.0;
        double filterSustain = 0.0;
    };

    using Ramp = juce::SmoothedValue<double>;

    struct Ramps
    {
        std::array<std::array<Ramp, numWaveforms>, numOscillators> waveforms;
        std::array<Ramp, numOscillators> oscLevel;
        Ramp noiseLevel;
        std::array<Ramp, numFilterTypes> filterTypes;
        juce::SmoothedValue<double, juce::ValueSmoothingTypes::Multiplicative> cutoffHz{1.0};
        Ramp k;
        Ramp envAmount;
        Ramp ampSustain;
        Ramp filterSustain;

        /** Calls function (ramp, frame member) for every ramp. */
        template <typename Function>
        void forEach (Frame& frame, Function&& function);
    };

    [[nodiscard]] Frame targetFrame() const noexcept;
    [[nodiscard]] EnvelopeTimes envelopeTimes (std::size_t attackIndex, double sustain) const noexcept;
    [[nodiscard]] bool isDefaultSound() const noexcept;
    void resetVoices() noexcept;
    void prepare (double newSampleRate) noexcept;
    void readParameters() noexcept;
    void nextFrames (int numFrames) noexcept;
    void handleMidi (const juce::MidiMessage& message) noexcept;
    void startNote (int note, float velocity) noexcept;
    void fadeOut (const Voice& voice) noexcept;
    void releaseNote (int note) noexcept;
    void releaseAll() noexcept;
    void render (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;
    [[nodiscard]] double nextSample (Voice& voice, const Frame& frame) const noexcept;
    [[nodiscard]] double nextFilterSample (Voice& voice, const Frame& frame, double input) const noexcept;
    void updateCutoff (Voice& voice, const Frame& frame) const noexcept;
    void applyLevel (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;

    std::atomic<bool> resetRequested{true};
    std::atomic<double> requestedSampleRate{44100.0};

    // Audio thread only.
    std::array<Voice, maxVoices> voices{};
    std::array<Voice, maxVoices> stolenVoices{}; ///< fading out
    std::uint64_t noteCounter = 0;
    double currentRate = 44100.0;
    std::array<double, numOscillators> pitchRatio{1.0, 1.0};
    EnvelopeTimes ampTimes;
    EnvelopeTimes filterTimes;
    Ramps ramps;
    std::array<Frame, maxFrames> frames{};
    bool framesConstant = false; ///< every frame holds the target values
    juce::SmoothedValue<float> levelGain{1.0f};
};
} // namespace vibe::audio
