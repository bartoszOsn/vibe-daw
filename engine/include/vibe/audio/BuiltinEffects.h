#pragma once

#include "vibe/audio/AutomationState.h"
#include "vibe/audio/BuiltinParameters.h"

#include <tracktion_engine/tracktion_engine.h>

#include <array>
#include <atomic>
#include <utility>
#include <vector>

namespace vibe::audio
{
/**
    Built-in audio effects (T-046): EQ, compressor, reverb, delay, chorus and a low/high-pass filter.

    | pluginId     | class                    | Tracktion type     | DSP                                              |
    |--------------|--------------------------|--------------------|--------------------------------------------------|
    | "eq"         | BuiltinEqPlugin          | "vibeEq"           | Tracktion's 4-band EqualiserPlugin (subclass)   |
    | "compressor" | BuiltinCompressorPlugin  | "vibeCompressor"   | own: feed-forward, dB-domain hard knee           |
    | "reverb"     | BuiltinReverbPlugin      | "vibeReverb"       | juce::Reverb (Freeverb)                          |
    | "delay"      | BuiltinDelayPlugin       | "vibeDelay"        | own: stereo feedback delay                       |
    | "chorus"     | BuiltinChorusPlugin      | "vibeChorus"       | own: modulated delay, stereo LFO                 |
    | "filter"     | BuiltinFilterPlugin      | "vibeFilter"       | own: 12 dB/oct state-variable low/high-pass      |

    Why own plugins instead of Tracktion's (ADR, T-046): Tracktion's CompressorPlugin works on linear amplitudes
    (threshold as a gain, ratio as 1/ratio), so its static curve is not the dB curve "threshold + (input -
    threshold) / ratio"; its DelayPlugin has no automatable delay time and allocates on the audio thread; its
    ChorusPlugin and LowPassPlugin expose no automatable parameters (filter mode is a string). The reverb wraps
    juce::Reverb so its parameters can be given in percent. The EQ is Tracktion's (its parameter ids are mapped to
    readable ids in model::builtinDeviceTypes()).

    Parameters: from a spec table (BuiltinParameters.h), except the EQ's.

    Determinism (golden renders): all DSP state is cleared in initialise() and reset(); there is no randomness.
    Smoothing: gain-like parameters (delay mix/feedback, compressor makeup, chorus depth/mix) ramp linearly over
    20 ms after a change, the delay time over 50 ms (interpolated read, no jump); the reverb's juce::Reverb ramps
    its own gains; the filter cutoff glides. After initialise() or reset() every ramp starts at the set value, so a
    render with fixed parameters is the same as without smoothing.
    Audio thread: applyToBuffer() does not allocate, lock, log or do I/O; buffers are allocated in initialise()
    (message thread).
*/

/** Base of the built-in effects: parameters from a spec table (BuiltinParameters.h). */
class BuiltinEffectPlugin : public BuiltinParameterPlugin
{
public:
    using BuiltinParameterPlugin::BuiltinParameterPlugin;

    bool takesMidiInput() override { return false; }
    bool takesAudioInput() override { return true; }
    bool isSynth() override { return false; }
    int getNumOutputChannelsGivenInputs (int numInputChannels) override { return juce::jmin (numInputChannels, 2); }
};

/**
    "eq": Tracktion's 4-band EqualiserPlugin (low shelf, two peaks, high shelf; gains -20..+20 dB, frequencies
    20..20000 Hz, Q 0.1..4). Differences: its own type name and display name "EQ", and the shelves default to
    Q = 1/sqrt(2) (Butterworth shelf; Tracktion's 0.5 gives a shallower shelf, e.g. only +4.8 dB one octave below a
    +6 dB low shelf). Every state property exists from creation (written without undo). Parameter ids are mapped
    to readable ids in model::builtinDeviceTypes() (Tracktion's own ids are e.g. "Low-pass freq").
*/
class BuiltinEqPlugin final : public tracktion::EqualiserPlugin, public StoredParameterValues
{
public:
    explicit BuiltinEqPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinEqPlugin() override;

    static const char* xmlTypeName;
    static const char* getPluginName() { return "EQ"; }
    static constexpr float shelfQ = 0.70710678f;

    juce::String getName() const override { return getPluginName(); }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getShortName (int) override { return getPluginName(); }
    juce::String getSelectableDescription() override { return getPluginName(); }

    /** T-077: the state value each parameter is attached to (AutomationState.h). */
    [[nodiscard]] juce::CachedValue<float>* storedValueOf (const tracktion::AutomatableParameter& parameter) override;

private:
    /** Brings a parameter up to date when undo/redo changes its state property (Tracktion's parameter only
        refreshes its cached value, not the value the DSP reads). */
    struct StateListener final : juce::ValueTree::Listener
    {
        explicit StateListener (BuiltinEqPlugin& eq)
            : owner (eq)
        {
        }
        void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;
        BuiltinEqPlugin& owner;
    };

    /** The state values and their parameters, in pairs. */
    [[nodiscard]] std::array<std::pair<juce::CachedValue<float>*, tracktion::AutomatableParameter*>, 12> pairs();

    StateListener stateListener{*this};
};

/**
    "compressor": feed-forward compressor, stereo linked, hard knee, computed in dB.

    Per sample: level = 20 log10 (max |channel|); target gain reduction (dB) = (level - threshold) * (1 - 1/ratio)
    above the threshold, else 0; smoothed by a decoupled peak detector (Giannoulis, Massberg, Reiss 2012): the
    release stage y1 = max (x, aR y1 + (1 - aR) x), then the attack stage y = aA y + (1 - aA) y1, with
    a = exp (-1 / (time * sampleRate)). Output = input * 10^((makeup - y) / 20). A steady sine 20 dB over the
    threshold at 4:1 settles at 15 dB gain reduction; a signal below the threshold passes unchanged.

    Sidechain (T-136): with a source the level is that of the source, in the buffer's channels firstSidechainChannel and
    the next one. The graph gives a buffer with these channels only to a compressor that has a source (Sidechain.h).

    Parameters: threshold -60..0 dB (default -20), ratio 1..20 (default 4), attack 0.1..100 ms (default 10),
    release 10..1000 ms (default 100), makeup 0..24 dB (default 0).
*/
class BuiltinCompressorPlugin final : public BuiltinEffectPlugin
{
public:
    explicit BuiltinCompressorPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinCompressorPlugin() override;

    static const char* xmlTypeName;
    static const char* getPluginName() { return "Compressor"; }
    static constexpr int firstSidechainChannel = 2;
    juce::String getPluginType() override { return xmlTypeName; }

    enum Parameter : std::size_t
    {
        threshold,
        ratio,
        attack,
        release,
        makeup
    };

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override {}
    void reset() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;

    /** T-127: starts or stops noting the gain reduction in live playback (off by default). Message thread. */
    void watchGainReduction (bool watch) noexcept;
    /** T-127: the strongest gain reduction (y above, dB >= 0, without makeup) since the last call; 0 if nothing was
        processed or it is not watched. Message thread. */
    [[nodiscard]] float takeGainReductionDb() noexcept { return strongestReduction.exchange (0.0f); }

private:
    std::atomic<bool> resetRequested{true};
    double rate = 44100.0;
    double releaseState = 0.0; ///< y1, dB of gain reduction (audio thread)
    double attackState = 0.0;  ///< y, dB of gain reduction (audio thread)
    std::atomic<bool> reductionWatched{false};
    std::atomic<float> strongestReduction{0.0f};
    juce::SmoothedValue<double> makeupDb{0.0}; ///< audio thread
};

/**
    "reverb": juce::Reverb (Freeverb). Parameters: size 0..100 % (default 50), damping 0..100 % (default 50),
    width 0..100 % (default 100), mix 0..100 % (default 25; dry gain 1 - mix, wet gain mix).
*/
class BuiltinReverbPlugin final : public BuiltinEffectPlugin
{
public:
    explicit BuiltinReverbPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinReverbPlugin() override;

    static const char* xmlTypeName;
    static const char* getPluginName() { return "Reverb"; }
    juce::String getPluginType() override { return xmlTypeName; }
    int getNumOutputChannelsGivenInputs (int) override { return 2; }
    double getTailLength() const override { return 5.0; }

    enum Parameter : std::size_t
    {
        size,
        damping,
        width,
        mix
    };

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override {}
    void reset() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;

private:
    [[nodiscard]] juce::Reverb::Parameters currentParameters() const noexcept;

    std::atomic<bool> resetRequested{true};
    juce::Reverb reverb; // audio thread, except setSampleRate() in initialise()
};

/** Length in beats (quarter notes) of a note value of the delay, by its index in the choices of `noteValue`: 1/1, 1/1
    dotted, 1/1 triplet, 1/2, ... 1/32 triplet. */
[[nodiscard]] constexpr double delayNoteBeats (std::size_t index) noexcept
{
    const auto straight = 4.0 / static_cast<double> (1 << (index / 3));
    return index % 3 == 1 ? straight * 1.5 : index % 3 == 2 ? straight * 2.0 / 3.0 : straight;
}

/**
    "delay": stereo feedback delay (each channel its own line, linear interpolation between samples). Per sample:
    delayed = line[t - time]; line[t] = in + feedback * delayed; out = (1 - mix) * in + mix * delayed.

    The time is `time` in ms, or, with `sync` on, the length of `noteValue` at the project tempo (T-146): beats * 60000
   / BPM, with the tempo at the start of each block. Both values stay stored whichever is in use.

    Changes: `time` glides over 50 ms while sync is off (the read position moves smoothly; no click), mix and feedback
    over 20 ms. With sync on, and when sync is switched, a new delay time (from the tempo or the note value) cross-fades
    from the old read position to the new one over 50 ms: the steps are much larger there, and a glide would be heard as
    a jump in pitch. What is in the line stays there and repeats at the new time. A change during a cross-fade waits for
    its end.

    The lines hold the longest note value at the slowest tempo a project allows (18 s: 6.9 MB per device at 48 kHz),
    so there is no limit to report. They are allocated in full in initialise(), because sync, note value and tempo can
    change on the audio thread (automation, tempo map).

    Parameters: time 1..2000 ms (default 250), sync off / on (default off), noteValue 1/1 .. 1/32, each also dotted and
    triplet (default 1/8; the stored value is the index in that list, so its order must never change), feedback 0..95 %
    (default 35), mix 0..100 % (default 30).
*/
class BuiltinDelayPlugin final : public BuiltinEffectPlugin
{
public:
    explicit BuiltinDelayPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinDelayPlugin() override;

    static const char* xmlTypeName;
    static const char* getPluginName() { return "Delay"; }
    juce::String getPluginType() override { return xmlTypeName; }
    double getTailLength() const override;

    static constexpr float maxTimeMs = 2000.0f;

    static constexpr std::size_t numNoteValues = 18;
    /** The slowest tempo of a project (schema: tempoBpm minimum). */
    static constexpr double minTempoBpm = 20.0;
    /** The longest delay: a dotted whole note at the slowest tempo. */
    static constexpr double maxSyncedTimeMs = delayNoteBeats (1) * 60000.0 / minTempoBpm;
    static_assert (maxSyncedTimeMs >= maxTimeMs);

    enum Parameter : std::size_t
    {
        time,
        sync,
        noteValue,
        feedback,
        mix
    };

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override {}
    void reset() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;

private:
    std::atomic<bool> resetRequested{true};
    double rate = 44100.0;
    static constexpr double timeRampSeconds = 0.05;

    [[nodiscard]] bool isSynced() const noexcept { return value (sync) >= 0.5f; }
    /** The set delay time, at this tempo if synced. */
    [[nodiscard]] double timeMsAt (double bpm) const noexcept;

    std::array<std::vector<float>, 2> lines; // sized in initialise() (message thread)
    int writePosition = 0;
    int written = 0; ///< samples written since the reset, at most the line length: older ones count as silence
    // Cross-fade between two read positions (audio thread).
    int fadeLength = 1;
    int fadeRemaining = 0;                         ///< samples left; 0: only delaySamples is read
    double fadedDelay = 1.0;                       ///< the read position that fades out
    bool readingSynced = false;                    ///< whether delaySamples is (or fades to) a synced time
    juce::SmoothedValue<double> delaySamples{1.0}; ///< audio thread
    juce::SmoothedValue<float> feedbackGain{0.0f}; ///< audio thread
    juce::SmoothedValue<float> mixAmount{0.0f};    ///< audio thread
};

/**
    "chorus": a modulated delay per channel, linear interpolation. Delay = 10 ms + depth * (1 + sin (phase)) / 2,
    the right channel's LFO 90 degrees ahead; out = (1 - mix) * in + mix * delayed. The LFO starts at phase 0.
    Parameters: rate 0.05..5 Hz (default 0.8), depth 0..10 ms (default 3), mix 0..100 % (default 50).
*/
class BuiltinChorusPlugin final : public BuiltinEffectPlugin
{
public:
    explicit BuiltinChorusPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinChorusPlugin() override;

    static const char* xmlTypeName;
    static const char* getPluginName() { return "Chorus"; }
    juce::String getPluginType() override { return xmlTypeName; }
    int getNumOutputChannelsGivenInputs (int) override { return 2; }

    static constexpr double baseDelayMs = 10.0;
    static constexpr double maxDepthMs = 10.0;

    enum Parameter : std::size_t
    {
        rate,
        depth,
        mix
    };

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override {}
    void reset() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;

private:
    std::atomic<bool> resetRequested{true};
    double sampleRate_ = 44100.0;
    std::array<std::vector<float>, 2> lines; // sized in initialise() (message thread)
    int writePosition = 0;
    double phase = 0.0;                            ///< LFO phase in radians
    juce::SmoothedValue<double> depthSamples{0.0}; ///< audio thread
    juce::SmoothedValue<float> mixAmount{0.0f};    ///< audio thread
};

/**
    "filter": 12 dB/oct state-variable filter (topology-preserving transform, Zavalishin / Cytomic), low-pass or
    high-pass. Cutoff changes glide over 20 ms (no zipper noise). Parameters: mode 0 = low-pass, 1 = high-pass
    (default 0), cutoff 20..20000 Hz (default 1000, logarithmic-like knob), resonance Q 0.5..10 (default 0.707 =
    Butterworth, no peak).
*/
class BuiltinFilterPlugin final : public BuiltinEffectPlugin
{
public:
    explicit BuiltinFilterPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinFilterPlugin() override;

    static const char* xmlTypeName;
    static const char* getPluginName() { return "Filter"; }
    juce::String getPluginType() override { return xmlTypeName; }

    enum Parameter : std::size_t
    {
        mode,
        cutoff,
        resonance
    };

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override {}
    void reset() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;

private:
    std::atomic<bool> resetRequested{true};
    double sampleRate_ = 44100.0;
    juce::SmoothedValue<double, juce::ValueSmoothingTypes::Multiplicative> cutoffHz{1000.0};
    std::array<double, 2> ic1{};
    std::array<double, 2> ic2{};
};

/** Registers every built-in effect type with Tracktion's PluginManager (EngineHost). */
void registerBuiltinEffects (tracktion::PluginManager& pluginManager);
} // namespace vibe::audio
