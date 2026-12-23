#pragma once

#include "vibe/audio/AutomationState.h"

#include <tracktion_engine/tracktion_engine.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace vibe::audio
{
/**
    The default built-in instrument "synth" (T-017): a small polyphonic subtractive synth.

    Sound: per voice a band-limited (polyBLEP) sawtooth mixed with a sine at the same pitch, a fixed
    12 dB/oct low-pass (state-variable filter, 3 kHz), a linear ADSR (5 ms / 250 ms / 0.7 / 150 ms) and a
    velocity-scaled level (linear in velocity; velocity 127 = oscillator level -6 dBFS). Both output channels carry
    the same signal. 16 voices; when all are busy the oldest voice is stolen.

    Determinism (golden renders, ADR-016): the output depends only on the MIDI input and the sample rate.
    Every note starts at oscillator phase 0, there is no LFO, noise or randomness, all voices are cleared
    when the plugin is (re)initialised, and all state is computed in double precision from sample counters
    or plain additions (no time- or address-dependent values). Tracktion's 4OSC was not used because its
    oscillators start each note at a random phase (tracktion::Oscillator::start uses a randomly seeded
    juce::Random), so its renders differ run to run.

    MIDI handling is sample accurate: the block is split at each event's timestamp. Note on (velocity > 0)
    starts a voice, note off releases every held voice of that note, all-notes-off / all-sound-off and
    Tracktion's isAllNotesOff flag release all voices.

    Registered with Tracktion's PluginManager as a built-in type (EngineHost); the Edit stores it as a
    PLUGIN with type xmlTypeName, so it is saved and loaded with the project.

    Parameters (T-041): "level" (output level in dB, minLevelDb..maxLevelDb, linear in dB, default 0 dB = exactly
    unity, so renders at the default are bit-identical to the synth without the parameter). It is a Tracktion
    AutomatableParameter attached to the plugin state property levelDbProperty() with the Edit's UndoManager, so
    setting it records an undo action and the value is saved with the Edit. Level changes are ramped over
    levelSmoothingSeconds during playback; a (re)initialised plugin starts at the current level.

    Threading: voices are only touched on the audio (or render) thread inside applyToBuffer(); initialise(),
    reset() and midiPanic() only set an atomic flag that the next applyToBuffer() call acts on. applyToBuffer()
    does not allocate, lock, log or do I/O.
*/
class BuiltinSynthPlugin final : public tracktion::Plugin, public StoredParameterValues
{
public:
    explicit BuiltinSynthPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinSynthPlugin() override;

    /** T-077: the state value the level parameter is attached to (AutomationState.h). */
    [[nodiscard]] juce::CachedValue<float>* storedValueOf (const tracktion::AutomatableParameter& parameter) override
    {
        return &parameter == levelParam.get() ? &levelDb : nullptr;
    }

    BuiltinSynthPlugin (const BuiltinSynthPlugin&) = delete;
    BuiltinSynthPlugin& operator= (const BuiltinSynthPlugin&) = delete;

    /** Plugin type stored in the Edit ("vibeSynth"). */
    static const char* xmlTypeName;
    static const char* getPluginName() { return "Synth"; }

    static constexpr int maxVoices = 16;
    static constexpr double attackSeconds = 0.005;
    static constexpr double decaySeconds = 0.25;
    static constexpr double sustainLevel = 0.7;
    static constexpr double releaseSeconds = 0.15;
    static constexpr double filterCutoffHz = 3000.0;

    static constexpr float minLevelDb = -60.0f;
    static constexpr float maxLevelDb = 6.0f;
    static constexpr double levelSmoothingSeconds = 0.02;

    /** Parameter id of the output level ("level"). */
    static const char* levelParameterId;

    /** State property of the output level in dB ("vibeLevelDb"). */
    [[nodiscard]] static const juce::Identifier& levelDbProperty();

    /** The output level parameter (id levelParameterId, value in dB). */
    [[nodiscard]] tracktion::AutomatableParameter& levelParameter() const noexcept { return *levelParam; }

    juce::String getName() const override { return getPluginName(); }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getShortName (int) override { return getPluginName(); }
    juce::String getSelectableDescription() override { return getPluginName(); }

    bool takesMidiInput() override { return true; }
    bool takesAudioInput() override { return false; }
    bool isSynth() override { return true; }
    bool producesAudioWhenNoAudioInput() override { return true; }
    int getNumOutputChannelsGivenInputs (int) override { return 2; }
    double getTailLength() const override { return releaseSeconds; }

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override;
    void reset() override;
    void midiPanic() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;
    void restorePluginStateFromValueTree (const juce::ValueTree& source) override;

private:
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

    void resetVoices() noexcept;
    void prepare (double newSampleRate) noexcept;
    void handleMidi (const juce::MidiMessage& message) noexcept;
    void startNote (int note, float velocity) noexcept;
    void releaseNote (int note) noexcept;
    void releaseAll() noexcept;
    void render (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;
    [[nodiscard]] double nextSample (Voice& voice) noexcept;
    void applyLevel (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;

    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;

    // Message thread (the parameter's current value is read on the audio thread; it is atomic).
    juce::CachedValue<float> levelDb;
    tracktion::AutomatableParameter::Ptr levelParam;

    std::atomic<bool> resetRequested{true};
    std::atomic<double> requestedSampleRate{44100.0};

    // Audio thread only.
    std::array<Voice, maxVoices> voices{};
    std::uint64_t noteCounter = 0;
    double currentRate = 0.0;
    double attackStep = 0.0;
    double decayStep = 0.0;
    double releaseSamples = 1.0;
    double filterA1 = 0.0;
    double filterA2 = 0.0;
    double filterA3 = 0.0;
    juce::SmoothedValue<float> levelGain{1.0f};
};
} // namespace vibe::audio
