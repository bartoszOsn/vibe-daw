#include "vibe/model/TrackInputs.h"

#include "vibe/model/LiveNotes.h"
#include "vibe/model/Tracks.h"
#include "vibe/model/Transport.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>

namespace vibe::model
{
namespace
{
const juce::Identifier audioInputProperty{"vibeAudioInput"};
const juce::Identifier midiInputProperty{"vibeMidiInput"};
const juce::Identifier monitorProperty{"vibeMonitor"};
const juce::Identifier armedProperty{"vibeArmed"};

juce::String toJuceString (const std::string& text)
{
    return juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
}

std::vector<std::string> parseChannels (const juce::String& stored)
{
    std::vector<std::string> channels;
    if (stored.isEmpty())
        return channels;
    const auto parsed = nlohmann::json::parse (stored.toStdString(), nullptr, false);
    if (!parsed.is_array())
        return channels;
    for (const auto& name : parsed)
        if (name.is_string())
            channels.push_back (name.get<std::string>());
    return channels;
}

juce::String storeChannels (const std::vector<std::string>& channels)
{
    if (channels.empty())
        return {};
    return toJuceString (nlohmann::json (channels).dump());
}

/** Sets or removes (empty value) a property through the Edit's UndoManager; records nothing if unchanged. */
void setOrRemove (tracktion::AudioTrack& track, const juce::Identifier& property, const juce::String& value)
{
    auto* undoManager = &track.edit.getUndoManager();
    if (value.isEmpty())
    {
        if (track.state.hasProperty (property))
            track.state.removeProperty (property, undoManager);
    }
    else if (track.state.getProperty (property).toString() != value || !track.state.hasProperty (property))
    {
        track.state.setProperty (property, value, undoManager);
    }
}

juce::AudioIODevice* currentAudioDevice (tracktion::Engine& engine)
{
    return engine.getDeviceManager().deviceManager.getCurrentAudioDevice();
}

/** Device channel indices of the named active input channels, nothing if one of them is not there. */
std::optional<std::vector<int>> inputChannelIndices (tracktion::Engine& engine, const std::vector<std::string>& names)
{
    auto* device = currentAudioDevice (engine);
    if (device == nullptr)
        return std::nullopt;
    const auto deviceNames = device->getInputChannelNames();
    const auto active = device->getActiveInputChannels();
    std::vector<int> indices;
    for (const auto& name : names)
    {
        const auto index = deviceNames.indexOf (toJuceString (name));
        if (index < 0 || !active[index])
            return std::nullopt;
        indices.push_back (index);
    }
    return indices;
}

bool isStereoPairOrMono (const std::vector<int>& indices)
{
    return indices.size() == 1 || (indices.size() == 2 && indices[0] % 2 == 0 && indices[1] == indices[0] + 1);
}

tracktion::InputDevice* findWaveInput (tracktion::Engine& engine, const std::vector<std::string>& names)
{
    const auto indices = inputChannelIndices (engine, names);
    if (!indices || !isStereoPairOrMono (*indices))
        return nullptr;
    for (auto* device : engine.getDeviceManager().getWaveInputDevices())
    {
        if (device == nullptr || device->isTrackDevice() || !device->isEnabled())
            continue;
        const auto& channels = device->getChannels();
        if (channels.size() != indices->size())
            continue;
        bool same = true;
        for (std::size_t i = 0; i < channels.size(); ++i)
            same = same && channels[i].indexInDevice == (*indices)[i];
        if (same)
            return device;
    }
    return nullptr;
}

tracktion::InputDevice* findMidiInput (tracktion::Engine& engine, const std::string& id)
{
    for (auto& device : engine.getDeviceManager().getMidiInDevices())
        if (device != nullptr && !device->isTrackDevice() && device->getDeviceID() == toJuceString (id))
            return device->isEnabled() ? device.get() : nullptr;
    return nullptr;
}

/** What a track wants from an input device. */
struct Want
{
    tracktion::EditItemID trackId;
    bool armed = false;
    schema::TrackMonitor monitor = schema::TrackMonitor::auto_;

    [[nodiscard]] bool wantsToHear() const noexcept
    {
        return monitor == schema::TrackMonitor::in || (monitor == schema::TrackMonitor::auto_ && armed);
    }
};

/** The device monitor mode and the tracks to assign the device to (see the comment in the header). */
struct Plan
{
    tracktion::InputDevice::MonitorMode mode = tracktion::InputDevice::MonitorMode::off;
    std::vector<const Want*> assigned;
};

Plan planFor (const std::vector<Want>& wants)
{
    const bool anyWantsToHear =
        std::any_of (wants.begin(), wants.end(), [] (const Want& w) { return w.wantsToHear(); });
    const bool anyArmedSilent = std::any_of (wants.begin(), wants.end(), [] (const Want& w)
                                             { return w.armed && w.monitor == schema::TrackMonitor::off; });
    Plan plan;
    if (anyWantsToHear && !anyArmedSilent)
    {
        plan.mode = tracktion::InputDevice::MonitorMode::on;
        for (const auto& want : wants)
            if (want.wantsToHear() || want.armed)
                plan.assigned.push_back (&want);
        return plan;
    }
    // Nobody wants to hear it, or a conflict (see the header): never monitored; armed tracks stay assigned.
    plan.mode = tracktion::InputDevice::MonitorMode::off;
    for (const auto& want : wants)
        if (want.armed)
            plan.assigned.push_back (&want);
    return plan;
}

/** Tracktion offers each pair of neighbouring input channels either as two mono inputs or as one stereo input,
    engine-wide (DeviceManager::setDeviceInChannelStereo). A pair is stereo while a track of this Edit has chosen it
    as its stereo input, else mono. Rebuilds Tracktion's device lists (synchronously) if a pair changes. */
void syncStereoPairs (tracktion::Edit& edit)
{
    auto& engine = edit.engine;
    auto* device = currentAudioDevice (engine);
    if (device == nullptr || edit.getTransport().isRecording())
        return; // a rebuild would end a recording's input instances

    juce::BigInteger stereo;
    for (auto* track : arrangementTracks (edit))
    {
        if (trackKind (*track) != schema::TrackKind::audio)
            continue;
        const auto choice = trackInput (*track);
        if (choice.audioChannels.size() != 2)
            continue;
        if (const auto indices = inputChannelIndices (engine, choice.audioChannels);
            indices && isStereoPairOrMono (*indices))
            stereo.setBit ((*indices)[0] / 2);
    }

    auto& deviceManager = engine.getDeviceManager();
    bool changed = false;
    for (int pair = 0; pair * 2 + 1 < device->getInputChannelNames().size(); ++pair)
    {
        if (deviceManager.isDeviceInChannelStereo (pair * 2) != stereo[pair])
        {
            deviceManager.setDeviceInChannelStereo (pair * 2, stereo[pair]);
            changed = true;
        }
    }
    if (changed)
        deviceManager.dispatchPendingUpdates(); // rebuild the wave inputs (and the contexts' instances) now
}

bool isInputTrack (const tracktion::AudioTrack& track)
{
    return trackKind (track) != schema::TrackKind::return_;
}
} // namespace

TrackInputChoice trackInput (const tracktion::AudioTrack& track)
{
    TrackInputChoice choice;
    choice.audioChannels = parseChannels (track.state.getProperty (audioInputProperty).toString());
    choice.midiInput = track.state.getProperty (midiInputProperty).toString().toStdString();
    return choice;
}

void setTrackInput (tracktion::AudioTrack& track, const TrackInputChoice& input)
{
    setOrRemove (track, audioInputProperty, storeChannels (input.audioChannels));
    setOrRemove (track, midiInputProperty, toJuceString (input.midiInput));
}

schema::TrackMonitor trackMonitor (const tracktion::AudioTrack& track)
{
    const auto value = track.state.getProperty (monitorProperty).toString();
    if (value == "in")
        return schema::TrackMonitor::in;
    if (value == "off")
        return schema::TrackMonitor::off;
    return schema::TrackMonitor::auto_;
}

void setTrackMonitor (tracktion::AudioTrack& track, schema::TrackMonitor monitor)
{
    const juce::String value = monitor == schema::TrackMonitor::in    ? "in"
                               : monitor == schema::TrackMonitor::off ? "off"
                                                                      : "";
    setOrRemove (track, monitorProperty, value);
}

bool isTrackArmed (const tracktion::AudioTrack& track)
{
    // A track without an input is never armed, also before TrackInputSync has removed a stale vibeArmed (e.g.
    // right after the undo of the track.setInput that gave it the input).
    return static_cast<bool> (track.state.getProperty (armedProperty, false)) && !trackInput (track).isNone();
}

void removeArmState (juce::ValueTree& copiedTrackState)
{
    copiedTrackState.removeProperty (armedProperty, nullptr);
}

void setTrackArmed (tracktion::AudioTrack& track, bool armed)
{
    if (armed)
        track.state.setProperty (armedProperty, true, nullptr);
    else
        track.state.removeProperty (armedProperty, nullptr);
}

std::optional<schema::TrackInput> toSchemaTrackInput (const tracktion::AudioTrack& track)
{
    const auto choice = trackInput (track);
    if (choice.isNone())
        return std::nullopt;
    schema::TrackInput input;
    if (!choice.audioChannels.empty())
        input.audioChannels = choice.audioChannels;
    if (!choice.midiInput.empty())
        input.midiInput = choice.midiInput;
    input.available = findInputDevice (track) != nullptr;
    return input;
}

std::vector<std::vector<std::string>> audioInputChoices (tracktion::Engine& engine)
{
    std::vector<std::vector<std::string>> choices;
    auto* device = currentAudioDevice (engine);
    if (device == nullptr)
        return choices;
    const auto names = device->getInputChannelNames();
    const auto active = device->getActiveInputChannels();
    for (int i = 0; i < names.size(); ++i)
        if (active[i])
            choices.push_back ({names[i].toStdString()});
    for (int i = 0; i + 1 < names.size(); i += 2)
        if (active[i] && active[i + 1])
            choices.push_back ({names[i].toStdString(), names[i + 1].toStdString()});
    return choices;
}

std::vector<std::string> midiInputChoices (tracktion::Engine& engine)
{
    std::vector<std::string> ids{allMidiInputsId};
    for (auto& device : engine.getDeviceManager().getMidiInDevices())
        if (device != nullptr && !device->isTrackDevice() && device->getDeviceID() != allMidiInputsId)
            ids.push_back (device->getDeviceID().toStdString());
    std::sort (ids.begin() + 1, ids.end());
    return ids;
}

tracktion::InputDevice* findInputDevice (const tracktion::AudioTrack& track)
{
    if (!isInputTrack (track))
        return nullptr;
    const auto choice = trackInput (track);
    auto& engine = track.edit.engine;
    if (!choice.audioChannels.empty())
        return trackKind (track) == schema::TrackKind::audio ? findWaveInput (engine, choice.audioChannels) : nullptr;
    if (!choice.midiInput.empty())
        return trackKind (track) == schema::TrackKind::midi ? findMidiInput (engine, choice.midiInput) : nullptr;
    return nullptr;
}

void stripRuntimeInputState (juce::XmlElement& editXml)
{
    for (auto* child = editXml.getFirstChildElement(); child != nullptr;)
    {
        auto* next = child->getNextElement();
        if (child->hasTagName (tracktion::IDs::INPUTDEVICES.toString()))
            editXml.removeChildElement (child, true);
        else if (child->hasTagName (tracktion::IDs::TRACK.toString()))
            child->removeAttribute (armedProperty.toString());
        else if (child->hasTagName (tracktion::IDs::FOLDERTRACK.toString()))
            stripRuntimeInputState (*child); // T-122: the tracks of a group
        child = next;
    }
}

TrackInputSync::TrackInputSync (tracktion::Edit& editToSync, const PlaybackController& playbackOfEdit,
                                const LiveNotes& liveNotesOfEdit)
    : edit (editToSync)
    , playback (playbackOfEdit)
    , liveNotes (liveNotesOfEdit)
    , state (editToSync.state)
{
    state.addListener (this);
    edit.engine.getDeviceManager().addChangeListener (this);
    triggerAsyncUpdate();
}

TrackInputSync::~TrackInputSync()
{
    cancelPendingUpdate();
    edit.engine.getDeviceManager().removeChangeListener (this);
    state.removeListener (this);
}

void TrackInputSync::applyIfPending()
{
    handleUpdateNowIfNeeded();
}

void TrackInputSync::handleAsyncUpdate()
{
    apply();
}

void TrackInputSync::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree.hasType (tracktion::IDs::TRACK) && (property == audioInputProperty || property == midiInputProperty ||
                                                 property == monitorProperty || property == armedProperty))
        triggerAsyncUpdate();
}

// T-122: grouped tracks are children of their group; a group brings its tracks along.
void TrackInputSync::valueTreeChildAdded (juce::ValueTree&, juce::ValueTree& child)
{
    if (tracktion::TrackList::isMovableTrack (child))
        triggerAsyncUpdate();
}

void TrackInputSync::valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree& child, int)
{
    if (tracktion::TrackList::isMovableTrack (child))
        triggerAsyncUpdate();
}

void TrackInputSync::changeListenerCallback (juce::ChangeBroadcaster*)
{
    // Tracktion rebuilt its device lists (and the playback context's input instances): reassign.
    triggerAsyncUpdate();
}

void TrackInputSync::disarmTracksWithoutInput()
{
    for (auto* track : arrangementTracks (edit))
        if (track->state.hasProperty (armedProperty) && trackInput (*track).isNone())
            setTrackArmed (*track, false); // outside undo, like every arm change
}

void TrackInputSync::apply()
{
    JUCE_ASSERT_MESSAGE_THREAD
    cancelPendingUpdate();

    if (edit.isLoading())
        return;

    // The invariant "no input -> not armed" (see the header), whatever removed the input.
    disarmTracksWithoutInput();

    if (edit.isRendering() || !edit.shouldPlay())
        return;

    syncStereoPairs (edit);

    std::map<tracktion::InputDevice*, std::vector<Want>> wanted;
    for (auto* track : arrangementTracks (edit))
        if (auto* device = findInputDevice (*track))
            wanted[device].push_back ({track->itemID, isTrackArmed (*track), trackMonitor (*track)});

    auto& transport = edit.getTransport();
    if (playback.isPlayRequested() || transport.isPlaying() || liveNotes.hasPlayed())
        contextAllocatedForInputs = false; // playback or live notes use the context: it stays, as without inputs

    auto* context = transport.getCurrentPlaybackContext();
    if (context != nullptr && wanted.empty() && contextAllocatedForInputs && !transport.isRecording())
    {
        // No input to monitor any more: detach the Edit from the device again, as before the first input. Only a
        // context allocated here, and only while stopped with no play request (PlaybackController::keepPlaying()
        // takes a missing context while playing as a deliberate stop). No assignment is left to undo: every
        // instance goes with the context.
        transport.freePlaybackContext();
        contextAllocatedForInputs = false;
        return;
    }

    if (context == nullptr)
    {
        // Nothing to undo without a context; with an input to monitor, attach the Edit to the device now, so the
        // input can be heard while the transport is stopped.
        if (wanted.empty() || currentAudioDevice (edit.engine) == nullptr)
            return;
        transport.ensureContextAllocated();
        context = transport.getCurrentPlaybackContext();
        if (context == nullptr)
            return;
        contextAllocatedForInputs = true;
    }

    bool assignmentsChanged = false;
    for (auto* instance : context->getAllInputs())
    {
        if (instance == nullptr || instance->owner.isTrackDevice())
            continue;
        if (instance->isRecording())
            continue; // Tracktion refuses assignment changes while recording; caught up by a later update. Also
                      // Recorder (T-110): it takes an input that stops while the transport records for a device-list
                      // rebuild, so nothing here may punch a recording input out during a take.

        auto& device = instance->owner;
        const auto it = wanted.find (&device);
        const std::vector<Want> none;
        const auto& wants = it != wanted.end() ? it->second : none;
        const auto plan = planFor (wants);

        const auto isAssigned = [&plan] (tracktion::EditItemID id) {
            return std::any_of (plan.assigned.begin(), plan.assigned.end(),
                                [id] (const Want* w) { return w->trackId == id; });
        };

        for (const auto target : instance->getTargets())
            if (!isAssigned (target))
                assignmentsChanged = instance->removeTarget (target, nullptr).wasOk() || assignmentsChanged;

        const auto targets = instance->getTargets();
        for (const auto* want : plan.assigned)
        {
            if (!targets.contains (want->trackId))
            {
                [[maybe_unused]] const auto added = instance->setTarget (want->trackId, false, nullptr);
                assignmentsChanged = true;
            }
            if (instance->isRecordingEnabled (want->trackId) != want->armed)
            {
                instance->setRecordingEnabled (want->trackId, want->armed);
                assignmentsChanged = true;
            }
        }

        // Only devices in use: changing a mode restarts every transport (and is stored in the engine settings).
        // T-073: that restart ends a recording, so a mode change waits for the take to finish (Recorder::finishTake()
        // applies again).
        if (!wants.empty() && device.getMonitorMode() != plan.mode && !transport.isRecording())
            device.setMonitorMode (plan.mode);
    }

    // The live inputs are static nodes of the playback graph. Tracktion rebuilds it after some assignment changes
    // but not all (e.g. not when one of several assignments of a device is removed), so rebuild it here.
    if (assignmentsChanged)
        edit.restartPlayback();
}
} // namespace vibe::model
