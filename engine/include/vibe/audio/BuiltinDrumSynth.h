#pragma once

#include "vibe/audio/BuiltinParameters.h"
#include "vibe/audio/DrumVoices.h"

#include <tracktion_engine/tracktion_engine.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vibe::audio
{
/** The drums of the drum synth, in the order of its parameter table. */
enum class Drum : std::uint8_t
{
    kick,
    snare,
    clap,
    closedHat,
    openHat,
    lowTom,
    highTom,
    cymbal
};

inline constexpr std::size_t numDrums = 8;

/** The one key of each drum: its General MIDI note (kick C1 = 36, 60 = C4). */
inline constexpr std::array<int, numDrums> drumNotes{36, 38, 39, 42, 46, 45, 50, 49};

// clang-format off
/**
    The built-in instrument "drumSynth" (T-144): eight synthesised drums, no samples. The sounds are in DrumVoices.h.

    Parameters: every id starts with the name of its drum (Drum), e.g. kickTune; each drum has a Volume and a Pan.

    | Drum               | Own parameters                                                                             |
    |--------------------|--------------------------------------------------------------------------------------------|
    | kick               | Tune (Hz), Sweep (semitones the pitch falls), PitchDecay, Decay, Attack (click), Drive     |
    | snare              | Tune (Hz), ToneDecay, Noise (share of the noise), Decay (of the noise), Brightness (Hz)    |
    | clap               | Tone (Hz), Spread (ms between the claps), Decay                                            |
    | closedHat, openHat, cymbal | Tune (semitones), Decay, Tone (high-pass, Hz), Metal (share of the metallic partials) |
    | lowTom, highTom    | Tune (Hz), Sweep (semitones), Decay, Attack (stick)                                        |

    Playing: a note-on on a drum's key (drumNotes) starts it; other keys are silent. Drums always ring out: note-offs and
    all-notes-off do nothing, and neither do a seek, starting and stopping playback, or a loop that starts again. All
    sound off and muting the track fade every drum; bypass ends it (SkippedBlocks.h). A new hit of a drum fades the one
    before in fadeSeconds, and a closed hat fades the open one in the same way (in the order of the events: an open hat
    after a closed one sounds).

    Changing parameters: a hit keeps the settings it started with, so nothing can click; only Volume and Pan also act on
    sounding drums, ramped over smoothingSeconds. Pan has the law of the track pan (TrackFader.h). The drums are only
    added up, without a common stage, so one drum alone sounds exactly as in the mix (needed to split them, T-141).

    Determinism: as BuiltinSynth.h. The noise is seeded from the drum and the number of its hits since the last reset.

    Threading: as BuiltinSynth.h; renderHit() does not touch the playing voices.
*/
// clang-format on
class BuiltinDrumSynthPlugin final : public BuiltinParameterPlugin
{
public:
    explicit BuiltinDrumSynthPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinDrumSynthPlugin() override;

    BuiltinDrumSynthPlugin (const BuiltinDrumSynthPlugin&) = delete;
    BuiltinDrumSynthPlugin& operator= (const BuiltinDrumSynthPlugin&) = delete;

    /** Plugin type stored in the Edit ("vibeDrumSynth"). */
    static const char* xmlTypeName;
    static const char* getPluginName() { return "Drum Synth"; }

    static constexpr double smoothingSeconds = 0.02;
    static constexpr double fadeSeconds = 0.005;

    /** Index of each parameter in the spec table (value(), parameter()). */
    enum Parameter : std::size_t
    {
        kickTune,
        kickSweep,
        kickPitchDecay,
        kickDecay,
        kickAttack,
        kickDrive,
        kickVolume,
        kickPan,
        snareTune,
        snareToneDecay,
        snareNoise,
        snareDecay,
        snareBrightness,
        snareVolume,
        snarePan,
        clapTone,
        clapSpread,
        clapDecay,
        clapVolume,
        clapPan,
        closedHatTune,
        closedHatDecay,
        closedHatTone,
        closedHatMetal,
        closedHatVolume,
        closedHatPan,
        openHatTune,
        openHatDecay,
        openHatTone,
        openHatMetal,
        openHatVolume,
        openHatPan,
        lowTomTune,
        lowTomSweep,
        lowTomDecay,
        lowTomAttack,
        lowTomVolume,
        lowTomPan,
        highTomTune,
        highTomSweep,
        highTomDecay,
        highTomAttack,
        highTomVolume,
        highTomPan,
        cymbalTune,
        cymbalDecay,
        cymbalTone,
        cymbalMetal,
        cymbalVolume,
        cymbalPan,
        numParameters
    };

    /** The value of every parameter, by its index. */
    using Values = std::array<float, numParameters>;

    /** The set (not the automated) values. Message thread. */
    [[nodiscard]] Values setValues() const;

    /** One hit of a drum at full velocity, volume included, pan not: mono at renderHitSampleRate, as long as it sounds.
       Uses nothing but its arguments, so it may run on any thread (it allocates: not on the audio thread). */
    [[nodiscard]] static std::vector<float> renderHit (Drum drum, const Values& values);

    /** The same with setValues(). Message thread. */
    [[nodiscard]] std::vector<float> renderHit (Drum drum) const { return renderHit (drum, setValues()); }
    static constexpr double renderHitSampleRate = 48000.0;

    /** Of every drum: its strongest hit, 0 = none, else the velocity above 0 up to 1. */
    using Hits = std::array<float, numDrums>;
    /** T-169: starts or stops noting the hits of live playback (off by default). Message thread. */
    void watchHits (bool watch) noexcept;
    /** T-169: the hits since the last call; none if they are not watched. Message thread. */
    [[nodiscard]] Hits takeHits() noexcept;

    juce::String getPluginType() override { return xmlTypeName; }

    bool takesMidiInput() override { return true; }
    bool takesAudioInput() override { return false; }
    bool isSynth() override { return true; }
    bool producesAudioWhenNoAudioInput() override { return true; }
    int getNumOutputChannelsGivenInputs (int) override { return 2; }
    /** The longest decay of all drums. */
    double getTailLength() const override;

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override;
    void reset() override;
    void midiPanic() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;

private:
    static constexpr std::size_t hitsPerDrum = 4; ///< the sounding one and those it replaced, fading out
    static constexpr int maxFrames = 64;

    struct Hit
    {
        DrumVoice voice;
        bool started = false; ///< at least one sample was rendered
        bool fading = false;
        double fade = 1.0;
    };

    struct Channel
    {
        std::array<Hit, hitsPerDrum> hits;
        std::uint64_t hitCounter = 0;
        juce::SmoothedValue<float> left{1.0f};
        juce::SmoothedValue<float> right{1.0f};
    };

    template <typename ValueOf>
    [[nodiscard]] static DrumVoice makeVoice (Drum drum, const DrumHit& hit, ValueOf&& valueOf) noexcept;

    void prepare (double newSampleRate) noexcept;
    void readLevels (bool ramp) noexcept;
    void handleMidi (const juce::MidiMessage& message, bool live) noexcept;
    void noteHit (std::size_t drum, float velocity) noexcept;
    void startDrum (std::size_t drum, float velocity) noexcept;
    static void fadeOut (Channel& channel) noexcept;
    void fadeOutAll() noexcept;
    void render (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;
    void addHit (Hit& hit, double* output, int numSamples) const noexcept;

    std::atomic<bool> resetRequested{true};
    std::atomic<double> requestedSampleRate{44100.0};
    std::atomic<bool> hitsWatched{false};
    std::array<std::atomic<float>, numDrums> strongestHits{};
    static_assert (std::atomic<float>::is_always_lock_free);

    // Audio thread only.
    std::array<Channel, numDrums> channels;
    double currentRate = 44100.0;
    double nextBlockTime = 0.0; ///< where the playhead is if it does not jump, seconds
    bool wasPlaying = false;
};
} // namespace vibe::audio
