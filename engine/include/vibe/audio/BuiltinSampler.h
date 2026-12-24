#pragma once

#include "vibe/audio/SkippedBlocks.h"

#include <tracktion_engine/tracktion_engine.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>

namespace vibe::audio
{
namespace SamplerProperties
{
/** Properties of a SOUND child next to Tracktion's (T-147). All are optional: older projects do not have them. */
extern const juce::Identifier soundId;      ///< "s<number>", unique within the sampler (soundNumbers())
extern const juce::Identifier pan;          ///< -1..1
extern const juce::Identifier startSeconds; ///< position in the file
extern const juce::Identifier endSeconds;   ///< position in the file; 0 = the end of the file
extern const juce::Identifier chokeGroup;   ///< 0 = none
} // namespace SamplerProperties

/**
    The built-in Sampler instrument (T-045): Vibe's own lock-free sample player (ADR-029 pattern), used instead of
    tracktion::SamplerPlugin, whose audio callback locks, allocates a note object per note-on and waits for disk
    reads after every state change (docs/reports/T-045.md).

    State: one IDs::SOUND child of the plugin state per sample, with Tracktion's sampler properties
    IDs::source (file, resolved with SourceFileReference::findFileFromString like audio clip sources, so a
    project-relative `audio/<sha256>.<ext>` path follows the project folder), IDs::name, IDs::keyNote (root note),
    IDs::minNote / IDs::maxNote (key range, inclusive) and IDs::gainDb, plus Vibe's own (SamplerProperties, T-147): id,
    pan, start, end and choke group. Other properties are ignored. The children are edited by vibe::model (Sampler.h)
    through the Edit's UndoManager and saved with the Edit.

    Sound: a note-on starts one voice for every sound whose key range holds the note (overlapping ranges all play).
    A voice plays the file once from the sound's start to its end at playback rate
    2^((note - keyNote) / 12) * fileRate / outputRate (4-point cubic Hermite interpolation; at rate 1 the samples pass
    through unchanged), with gain gainDb + 20 * (velocity / 127 - 1) dB (velocity 127 = the sound's gain, velocity 1
    about -20 dB), and stops at the end of the file (at an earlier end it fades out just before it). Pan has the law of
    the track pan (TrackFader.h). A note of a sound in a choke group fades out the voices of the other sounds in the
    group over chokeSeconds. A note-off fades the note's voices out linearly over releaseSeconds. A mono file plays on
    both output channels; a stereo file plays left/right (further file channels are ignored). Voice pool: maxVoices
    preallocated voices; when all are busy the oldest one is stolen (cut). Output is deterministic (depends only on
    MIDI, sounds and sample rate), as the golden renders need. Bypass and mute end every note (SkippedBlocks.h).

    Threading:
    - Message thread: state changes mark the sounds dirty (AsyncUpdater); loadPendingSounds() / reloadSounds() then
      read the files (each distinct file once; files already decoded for the current set are reused) into an
      immutable, ref-counted SoundSet and publish it through a single atomic slot (`pending`). A set the audio side
      never picked up is freed right away when a newer one replaces it in the slot.
    - Audio (or offline render) thread, one at a time: at block start applyToBuffer() takes the pending set if the
      retire FIFO has room and the set before the previous one is drained. Voices whose sound is in the new set with
      the same id and file go on there (gain and pan ramp to the new values over smoothingSeconds, a new end counts at
      once; pitch and position stay), so changing one sound never cuts another. The other voices fade out in the
      previous set, which drains (still readable) and is handed back through a fixed-size lock-free FIFO. Voices hold
      plain pointers into a set; the audio side never touches reference counts. applyToBuffer() does not allocate,
      lock, log or do I/O.
    - The message thread frees handed-back sets (and their sample data) on the next publish, from a timer, or when
      the plugin is destroyed.
*/
class BuiltinSamplerPlugin final : public tracktion::Plugin, private juce::AsyncUpdater, private juce::Timer
{
public:
    explicit BuiltinSamplerPlugin (tracktion::PluginCreationInfo info);
    ~BuiltinSamplerPlugin() override;

    BuiltinSamplerPlugin (const BuiltinSamplerPlugin&) = delete;
    BuiltinSamplerPlugin& operator= (const BuiltinSamplerPlugin&) = delete;

    /** Plugin type stored in the Edit ("vibeSampler"). */
    static const char* xmlTypeName;
    static const char* getPluginName() { return "Sampler"; }

    static constexpr int maxVoices = 32;
    static constexpr double releaseSeconds = 0.01;
    static constexpr double chokeSeconds = 0.005;
    static constexpr double smoothingSeconds = 0.02;
    static constexpr float velocityRangeDb = 20.0f;

    /** The numbers of the ids ("s<number>") of the SOUND children of a sampler's state, in order. A sound without an id
        (from an older project) gets its position, 1 for the first, or the next number that is free: the same one every
        time, also after undo, as long as no sound is added or removed. So write the ids into the state before that
        (vibe::model does). */
    [[nodiscard]] static std::vector<int> soundNumbers (const juce::ValueTree& samplerState);

    /** A decoded file of the current sounds. */
    struct LoadedSound
    {
        const juce::AudioBuffer<float>& samples; ///< 1 or 2 channels
        double sampleRate = 0.0;

        [[nodiscard]] double lengthSeconds() const { return samples.getNumSamples() / sampleRate; }
    };

    /** Message thread: the audio of the sound with this number, or nullopt if it has none (unknown number, or the file
        is missing or unreadable). Valid until the sounds change. */
    [[nodiscard]] std::optional<LoadedSound> loadedSound (int soundNumber) const;

    /** Message thread: decodes `file` for a sound that is about to be set, so an unreadable file is known before
        anything changes (nullopt) and the next load does not read it again. */
    [[nodiscard]] std::optional<LoadedSound> preloadFile (const juce::File& file);

    /** Message thread: forgets the preloaded files that no sound uses. */
    void clearPreloadedFiles() { preloaded.clear(); }

    /** Message thread: if the sounds changed since the last load, loads and publishes them now. */
    void loadPendingSounds();

    /** Message thread: rebuilds the sound set now (files resolve again, e.g. after the project folder changed). */
    void reloadSounds();

    /** Message thread: sounds of the most recently loaded set that have audio (for tests and diagnostics). */
    [[nodiscard]] int getNumLoadedSounds() const noexcept;

    /** Message thread: sound sets still owned (current, pending, draining or handed back but not yet freed). */
    [[nodiscard]] int getNumOwnedSoundSets() const noexcept { return static_cast<int> (ownedSets.size()); }

    /** Message thread: frees sound sets the audio side has handed back. */
    void collectRetiredSoundSets();

    /** Message thread: whether the cleanup timer runs (started by every publish; stops when at most one set is
        owned or after a few ticks with nothing handed back). For tests. */
    [[nodiscard]] bool isCollectingRetiredSoundSets() const noexcept;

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
    void prepareForNextBlock (tracktion::TimePosition) override { skippedBlocks.prepared(); }
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;

private:
    /** A decoded file (message thread builds it; immutable afterwards). */
    struct SampleData : juce::ReferenceCountedObject
    {
        using Ptr = juce::ReferenceCountedObjectPtr<SampleData>;
        juce::File file;
        juce::AudioBuffer<float> buffer; ///< 1 or 2 channels
        double sampleRate = 44100.0;
    };

    struct Zone
    {
        SampleData::Ptr data;
        int soundNumber = 0;
        int keyNote = 60;
        int minNote = 0;
        int maxNote = 127;
        float gainLeft = 1.0f; ///< gain and pan
        float gainRight = 1.0f;
        int firstSample = 0;
        int endSample = 0; ///< exclusive; the length of the file unless the sound ends earlier
        int chokeGroup = 0;
    };

    /** An immutable set of zones, published to the audio side as a whole. */
    struct SoundSet : juce::ReferenceCountedObject
    {
        using Ptr = juce::ReferenceCountedObjectPtr<SoundSet>;
        std::vector<Zone> zones;
    };

    struct Voice
    {
        const SoundSet* set = nullptr; ///< nullptr: idle
        const Zone* zone = nullptr;
        int note = -1;
        bool held = false;
        bool releasing = false;
        std::uint64_t startOrder = 0;
        double position = 0.0;
        double increment = 1.0;
        float velocityGain = 0.0f;
        float gainLeft = 0.0f;
        float gainRight = 0.0f;
        int rampSamples = 0; ///< samples until gainLeft / gainRight reach the zone's
        float stepLeft = 0.0f;
        float stepRight = 0.0f;
        float fade = 1.0f;
        float fadeStep = 0.0f;
    };

    static constexpr int retireCapacity = 8;

    // Message thread.
    void handleAsyncUpdate() override;
    void timerCallback() override;
    void publish (SoundSet::Ptr set);
    void dropOwned (const SoundSet* set);
    [[nodiscard]] SampleData::Ptr findLoaded (const juce::File& file, const SoundSet& building) const;
    [[nodiscard]] SampleData::Ptr readSample (const juce::File& file) const;
    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;
    void valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& child) override;
    void valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& child, int index) override;
    void valueTreeRedirected (juce::ValueTree& tree) override;
    void soundsChanged();

    std::vector<SoundSet::Ptr> ownedSets; ///< every set the audio side may hold (or has handed back)
    SoundSet::Ptr latestSet;
    std::vector<SampleData::Ptr> preloaded;
    int idleCollectTicks = 0; ///< timer ticks in a row with nothing handed back

    // Shared.
    SkippedBlocks skippedBlocks;
    std::atomic<SoundSet*> pending{nullptr};
    std::array<SoundSet*, retireCapacity> retireSlots{};
    juce::AbstractFifo retireFifo{retireCapacity};
    std::atomic<bool> resetRequested{true};
    std::atomic<double> requestedSampleRate{44100.0};

    // Audio thread only.
    void takePendingSet() noexcept;
    void retire (SoundSet* set) noexcept;
    void retireDrainedSet() noexcept;
    void resetVoices() noexcept;
    void handleMidi (const juce::MidiMessage& message) noexcept;
    void startNote (int note, float velocity) noexcept;
    void startVoice (const Zone& zone, int note, float velocityGain) noexcept;
    void moveVoice (Voice& voice, const SoundSet& target) noexcept;
    void chokeOthers (const Zone& zone) noexcept;
    void releaseVoice (Voice& voice, double seconds = releaseSeconds) noexcept;
    void releaseNote (int note) noexcept;
    void releaseAll() noexcept;
    void render (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;
    void renderVoice (Voice& voice, float* left, float* right, int numSamples) noexcept;

    SoundSet* activeSet = nullptr;
    SoundSet* drainingSet = nullptr;
    std::array<Voice, maxVoices> voices{};
    std::uint64_t noteCounter = 0;
    double currentRate = 44100.0;
};
} // namespace vibe::audio
