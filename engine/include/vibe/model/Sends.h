#pragma once

#include "vibe/model/LiveChanges.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <vector>

namespace vibe::model
{
/**
    Return tracks and sends (T-048), on Tracktion's aux buses.

    A return track is an arrangement track of kind "return" (Tracks.h). Its plugin list starts with a
    tracktion::AuxReturnPlugin whose bus number (IDs::busNum) is the return's bus, unique among the Edit's return
    tracks; the return adds what is sent to that bus to its (otherwise silent) input. Its devices (effects), fader
    and meter follow as on any other track. A return track is solo-safe (Tracktion's IDs::soloIsolate): another
    track's solo does not silence it.

    A send is a tracktion::AuxSendPlugin on the sending track with the return's bus number. Its level lives in the
    plugin's IDs::auxSendSliderPos (a Tracktion fader position, -100..+6 dB). Its place in the plugin list makes
    it pre- or post-fader:
        devices..., pre-fader sends..., fader (TrackFaderPlugin), post-fader sends...
    so a pre-fader send taps the signal after the devices and before volume/pan, a post-fader send after them.
    Tracktion's AuxSendNode passes the track's signal on unchanged and sends nothing while the track is muted or
    silenced by a solo. Sends and returns are not devices (Devices.h does not report or count them). MIDI and
    audio tracks and groups (T-123: the group's processed sum) have sends, at most one per return track. Return tracks
    have none and are never in a group, so the aux routing never has a feedback loop.

    Tracktion's send-level parameter does not follow undo of its stored value; SendLevelSync keeps it in step.

    Mutating functions record their changes in the Edit's UndoManager and do not validate their arguments (command
    handlers do). Message thread only.
*/

/** The bus number of a return track (its AuxReturnPlugin's), or -1 if `track` is not a return track. */
[[nodiscard]] int returnBusNumber (tracktion::AudioTrack& track);

/** The smallest bus number that no return track of the Edit uses. */
[[nodiscard]] int unusedReturnBusNumber (tracktion::Edit& edit);

/** A PLUGIN ValueTree for the AuxReturnPlugin of a new return track on `busNumber`. */
[[nodiscard]] juce::ValueTree createReturnPluginState (int busNumber);

/** The return track using `busNumber`, or nullptr. */
[[nodiscard]] tracktion::AudioTrack* findReturnTrack (tracktion::Edit& edit, int busNumber);

/** The track's send to `busNumber`, or nullptr. */
[[nodiscard]] tracktion::AuxSendPlugin* findSend (tracktion::Track& track, int busNumber);

/** Level of a send in dB (-100 = -inf .. +6). */
[[nodiscard]] float sendLevelDb (tracktion::AuxSendPlugin& send);

/** True if the send comes before the track's fader in the plugin list. */
[[nodiscard]] bool isPreFaderSend (tracktion::AuxSendPlugin& send);

/** The track's sends as reported in project.get (plugin-list order: pre-fader, then post-fader). */
[[nodiscard]] std::vector<schema::Send> sendList (tracktion::Track& track);

/** True if one more plugin (a send) fits on the track (Tracktion's per-track plugin limit). */
[[nodiscard]] bool canAddSend (tracktion::Track& track);

/** Adds a send from `track` to `returnTrack` (a return track) at `levelDb` (clamped to -100..+6), before
    (preFader) or after the track's fader; gives the track its fader first if it has none. Throws
    std::runtime_error if Tracktion refuses the plugin. */
tracktion::AuxSendPlugin& addSend (tracktion::Track& track, tracktion::AudioTrack& returnTrack, float levelDb,
                                   bool preFader);

/** Sets a send's level (clamped to -100..+6 dB); records nothing if it is unchanged. */
void setSendLevelDb (tracktion::AuxSendPlugin& send, float levelDb, ChangeMode mode = ChangeMode::undoable);

/** T-101: where the send level is stored, for gestures (LiveChanges.h). */
[[nodiscard]] StoredValue sendLevelValue (tracktion::AuxSendPlugin& send);

void removeSend (tracktion::AuxSendPlugin& send);

/** Removes every send to `busNumber` from all tracks and groups (before a return track is deleted). */
void removeSendsTo (tracktion::Edit& edit, int busNumber);

/**
    Keeps every send's level parameter (which Tracktion's audio code reads) in step with its stored level, so that
    setSendLevelDb(), undo and redo take effect. Owned by model::Project; message thread only.
*/
class SendLevelSync final : private juce::ValueTree::Listener
{
public:
    explicit SendLevelSync (tracktion::Edit& edit);
    ~SendLevelSync() override;
    SendLevelSync (const SendLevelSync&) = delete;
    SendLevelSync& operator= (const SendLevelSync&) = delete;

private:
    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;

    tracktion::Edit& edit;
    juce::ValueTree state;
};
} // namespace vibe::model
