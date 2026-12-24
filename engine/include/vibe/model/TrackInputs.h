#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
class LiveNotes;
class PlaybackController;

/**
    Track inputs, input monitoring and arm (T-071), as Ableton Live has them per track.

    Our model is the source of truth; Tracktion's input assignments follow it:
    - The input choice and the monitor mode are properties of the track's ValueTree (vibeAudioInput: the channel
      names as a JSON array, vibeMidiInput: the MIDI input id, vibeMonitor: "in"/"off", missing = "auto"), written
      through the Edit's UndoManager (undoable, saved with the project). Channel names, not indices, so a choice
      survives a device change and becomes available again when a device with these channels is opened.
    - The arm state is the track property vibeArmed, written without undo. It is runtime state: never saved
      (stripRuntimeInputState() removes it from every serialised Edit) and not undoable. A track without an input
      is never armed: isTrackArmed() is false for it, and TrackInputSync removes vibeArmed (without undo) from every
      track that has no input, whatever removed the input (track.setInput, undo/redo, ...).
    - TrackInputSync derives Tracktion's state from it: for every track whose input exists now it assigns the
      tracktion::InputDevice (the WaveInputDevice of the channels or the MidiInputDevice) to the track
   (InputDeviceInstance::setTarget, outside the undo history), sets Tracktion's per-assignment arm flag
   (setRecordingEnabled, which tracktion recording uses) and the device's monitor mode.

    Mono and stereo audio inputs: Tracktion offers each pair of neighbouring input channels (first + second, ...)
    either as two mono inputs or as one stereo input, engine-wide (DeviceManager::setDeviceInChannelStereo; its
    EngineBehaviour alternative, describeWaveDevices, also changes how mono audio files are read and breaks mono
    clips). TrackInputSync makes a pair stereo while some track of the project has chosen it as its stereo input,
    else mono. While a pair is stereo, a track that chose one of its channels alone has an unavailable input
    (input.available = false in project.get) until no track uses the pair as stereo any more.

    Monitoring: Tracktion's monitor mode belongs to the input device, not the track, and Tracktion plays a device's
    input through a track iff the device is assigned to the track and its mode is "on" or "automatic" with the
    assignment armed. Per device, TrackInputSync picks the mode from the tracks using it: none wants to hear it
    -> "off" (assignments kept for the armed tracks, so they record); no track has monitor "off" and is armed ->
    "on", assigned to the tracks that want to hear it or are armed. Otherwise (the same input on several tracks, one
    armed with monitor "off" and another one that wants to hear it) monitoring is not possible per track; the device
    is set to "off" (never an unwanted monitor signal, which could feed back) and the input is not heard on any of
    these tracks until the conflict goes away.

    Every change of an assignment or monitor mode rebuilds the playback graph (Edit::restartPlayback, or Tracktion's
    restartAllTransports for a mode change); playback goes on from where it is (tested). T-073: a recording survives
    the assignment rebuilds (tested), but restartAllTransports ends it, so while recording a device's monitor mode is
    not changed; the mode follows when the take is finished (until then a changed monitor setting of another track
    on that input is not heard).

    Message thread only.
*/

/** The input a track asked for (track.setInput); both empty = no input. */
struct TrackInputChoice
{
    /** Audio tracks: one channel name, or the two names of a stereo pair. */
    std::vector<std::string> audioChannels;
    /** MIDI tracks: a MIDI input device id (midi.listInputs) or "all_midi_in". */
    std::string midiInput;

    [[nodiscard]] bool isNone() const noexcept { return audioChannels.empty() && midiInput.empty(); }
    bool operator== (const TrackInputChoice&) const = default;
};

/** Id of Tracktion's "All MIDI Ins" virtual input. */
inline constexpr const char* allMidiInputsId = "all_midi_in";

[[nodiscard]] TrackInputChoice trackInput (const tracktion::AudioTrack& track);
/** Records the change in the Edit's UndoManager; setting the current input records nothing. Does not validate. */
void setTrackInput (tracktion::AudioTrack& track, const TrackInputChoice& input);

[[nodiscard]] schema::TrackMonitor trackMonitor (const tracktion::AudioTrack& track);
/** Records the change in the Edit's UndoManager; setting the current mode records nothing. */
void setTrackMonitor (tracktion::AudioTrack& track, schema::TrackMonitor monitor);

[[nodiscard]] bool isTrackArmed (const tracktion::AudioTrack& track);
/** Outside the undo history (runtime state, see the comment above). */
void setTrackArmed (tracktion::AudioTrack& track, bool armed);

/** The track's input as project.get reports it (with `available`); nothing for "No input". */
[[nodiscard]] std::optional<schema::TrackInput> toSchemaTrackInput (const tracktion::AudioTrack& track);

/** The audio input choices of the open device: each active input channel alone, then each stereo pair of
    neighbouring channels (first + second, third + fourth, ...); empty without an open device or inputs. */
[[nodiscard]] std::vector<std::vector<std::string>> audioInputChoices (tracktion::Engine& engine);

/** The MIDI input ids a MIDI track can use: "all_midi_in" and every hardware or virtual MIDI input
    (midi.listInputs), enabled or not. */
[[nodiscard]] std::vector<std::string> midiInputChoices (tracktion::Engine& engine);

/** Tracktion's input device for the track's input if it exists now (open audio device with these channels, MIDI
    input present and enabled), else nullptr. */
[[nodiscard]] tracktion::InputDevice* findInputDevice (const tracktion::AudioTrack& track);

/** Removes the arm state from a copied track state (T-124). */
void removeArmState (juce::ValueTree& copiedTrackState);

/** Removes runtime input state from a serialised Edit (model::flushedEditXml): the tracks' arm state and
    Tracktion's input assignments (INPUTDEVICES), which TrackInputSync derives again after loading. */
void stripRuntimeInputState (juce::XmlElement& editXml);

/**
    Keeps Tracktion's input assignments and monitor modes in step with the tracks' inputs, monitor modes and arm
    state (see the comment above): after the commands (apply()), after undo/redo, track deletion and project open
    (ValueTree changes, asynchronously) and after device changes (Tracktion's DeviceManager change messages,
    asynchronously). Allocates the Edit's playback context while some track has an available input, so monitoring
    works while the transport is stopped, and frees a context it allocated itself again once no track has an
    available input, the transport is stopped and no playback is requested (`playback`); a context that playback
    allocated stays (as before T-071), and so does one that live notes have used (`liveNotes`, T-125).
    Owned by model::Project; message thread only.
*/
class TrackInputSync final : private juce::ValueTree::Listener, private juce::ChangeListener, private juce::AsyncUpdater
{
public:
    TrackInputSync (tracktion::Edit& edit, const PlaybackController& playback, const LiveNotes& liveNotes);
    ~TrackInputSync() override;
    TrackInputSync (const TrackInputSync&) = delete;
    TrackInputSync& operator= (const TrackInputSync&) = delete;

    /** Applies the current state to Tracktion now (also cancels a pending asynchronous update). Changes nothing
        while the Edit is loading or rendering or has no device to play on, and leaves the inputs of a device that
        is recording as they are (Tracktion refuses changes then); the next update catches up. */
    void apply();

    /** Applies pending changes now if an asynchronous update is due. */
    void applyIfPending();

private:
    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;
    void valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& child) override;
    void valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& child, int index) override;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void handleAsyncUpdate() override;
    void disarmTracksWithoutInput();

    tracktion::Edit& edit;
    const PlaybackController& playback;
    const LiveNotes& liveNotes;
    juce::ValueTree state;
    bool contextAllocatedForInputs = false; ///< the playback context was allocated by apply(), not by playback
};
} // namespace vibe::model
