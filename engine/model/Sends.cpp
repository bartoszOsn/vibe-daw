#include "vibe/model/Sends.h"

#include "vibe/audio/AutomationState.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace vibe::model
{
namespace
{
constexpr float minLevelDb = audio::TrackFaderPlugin::minVolumeDb; // -100 = -inf, as Tracktion's fader position 0
constexpr float maxLevelDb = audio::TrackFaderPlugin::maxVolumeDb;

float clampLevel (float levelDb)
{
    return std::isnan (levelDb) ? minLevelDb : std::clamp (levelDb, minLevelDb, maxLevelDb);
}

/** Rounds `value` to 1 / `scale` (as Tracks.cpp reports mixer values). */
double roundTo (float value, double scale)
{
    return std::round (static_cast<double> (value) * scale) / scale + 0.0; // + 0.0: no -0
}

tracktion::AuxReturnPlugin* returnPluginOf (tracktion::AudioTrack& track)
{
    if (trackKind (track) != schema::TrackKind::return_)
        return nullptr;
    return track.pluginList.findFirstPluginOfType<tracktion::AuxReturnPlugin>();
}

std::vector<tracktion::AuxSendPlugin*> sendsOf (tracktion::AudioTrack& track)
{
    std::vector<tracktion::AuxSendPlugin*> result;
    for (auto* plugin : track.pluginList)
        if (auto* send = dynamic_cast<tracktion::AuxSendPlugin*> (plugin))
            result.push_back (send);
    return result;
}
} // namespace

int returnBusNumber (tracktion::AudioTrack& track)
{
    const auto* plugin = returnPluginOf (track);
    return plugin != nullptr ? plugin->busNumber.get() : -1;
}

int unusedReturnBusNumber (tracktion::Edit& edit)
{
    std::set<int> used;
    for (auto* track : arrangementTracks (edit))
        if (const auto bus = returnBusNumber (*track); bus >= 0)
            used.insert (bus);

    int bus = 0;
    while (used.count (bus) > 0)
        ++bus;
    return bus;
}

juce::ValueTree createReturnPluginState (int busNumber)
{
    juce::ValueTree state (tracktion::IDs::PLUGIN);
    state.setProperty (tracktion::IDs::type, tracktion::AuxReturnPlugin::xmlTypeName, nullptr);
    state.setProperty (tracktion::IDs::busNum, busNumber, nullptr);
    return state;
}

tracktion::AudioTrack* findReturnTrack (tracktion::Edit& edit, int busNumber)
{
    if (busNumber < 0)
        return nullptr;
    for (auto* track : arrangementTracks (edit))
        if (returnBusNumber (*track) == busNumber)
            return track;
    return nullptr;
}

tracktion::AuxSendPlugin* findSend (tracktion::AudioTrack& track, int busNumber)
{
    for (auto* send : sendsOf (track))
        if (send->busNumber.get() == busNumber)
            return send;
    return nullptr;
}

float sendLevelDb (tracktion::AuxSendPlugin& send)
{
    // The stored value (follows undo at once), not the parameter that SendLevelSync updates.
    return clampLevel (tracktion::volumeFaderPositionToDB (send.gainLevel.get()));
}

bool isPreFaderSend (tracktion::AuxSendPlugin& send)
{
    auto* track = dynamic_cast<tracktion::AudioTrack*> (send.getOwnerTrack());
    if (track == nullptr)
        return false;
    auto* fader = findFader (*track);
    return fader != nullptr && track->pluginList.indexOf (&send) < track->pluginList.indexOf (fader);
}

std::vector<schema::Send> sendList (tracktion::AudioTrack& track)
{
    std::vector<schema::Send> result;
    for (auto* send : sendsOf (track))
    {
        schema::Send item;
        if (auto* returnTrack = findReturnTrack (track.edit, send->busNumber.get()))
            item.returnTrackId = returnTrack->itemID.toString().toStdString();
        else
            continue; // a send to no return (e.g. from a foreign Edit) is not reported
        item.levelDb = roundTo (sendLevelDb (*send), 1.0e4);
        item.preFader = isPreFaderSend (*send);
        result.push_back (std::move (item));
    }
    return result;
}

bool canAddSend (tracktion::AudioTrack& track)
{
    const auto limit = track.edit.engine.getEngineBehaviour().getEditLimits().maxPluginsOnTrack;
    // One more for the fader if the track has none yet (addSend adds it).
    const auto needed = findFader (track) != nullptr ? 1 : 2;
    return track.pluginList.size() + needed <= limit;
}

tracktion::AuxSendPlugin& addSend (tracktion::AudioTrack& track, tracktion::AudioTrack& returnTrack, float levelDb,
                                   bool preFader)
{
    // The fader must exist before the send so the send can be placed relative to it (Mixer.h).
    auto& fader = ensureFader (track);

    // Build the complete send state first, so that inserting it is a single undoable action that already holds
    // the bus and level (an undo then never leaves a defaulted property behind).
    auto state = tracktion::AuxSendPlugin::create();
    state.setProperty (tracktion::IDs::busNum, returnBusNumber (returnTrack), nullptr);
    state.setProperty (tracktion::IDs::auxSendSliderPos,
                       tracktion::decibelsToVolumeFaderPosition (clampLevel (levelDb)), nullptr);

    auto plugin = track.edit.getPluginCache().createNewPlugin (state);
    if (plugin == nullptr)
        throw std::runtime_error ("Tracktion could not create the send");

    // Pre-fader: just before the fader (after the devices and earlier pre-fader sends); post-fader: at the end.
    const auto listIndex = preFader ? track.pluginList.indexOf (&fader) : -1;
    track.pluginList.insertPlugin (plugin, listIndex, nullptr);

    auto* send = dynamic_cast<tracktion::AuxSendPlugin*> (plugin.get());
    if (send == nullptr || track.pluginList.indexOf (send) < 0)
        throw std::runtime_error ("Tracktion did not add the send (plugin limit reached?)");
    return *send;
}

void setSendLevelDb (tracktion::AuxSendPlugin& send, float levelDb, ChangeMode mode)
{
    const auto position = tracktion::decibelsToVolumeFaderPosition (clampLevel (levelDb));
    // Written on the state (with undo); SendLevelSync updates the parameter. AuxSendPlugin::setGainDb() would write
    // through the parameter, without undo. T-077: setStoredValue keeps an automated parameter's explicit value.
    if (!juce::exactlyEqual (send.gainLevel.get(), position))
        audio::setStoredValue (*send.gain, send.gainLevel, position, undoManagerFor (send.edit, mode));
}

StoredValue sendLevelValue (tracktion::AuxSendPlugin& send)
{
    return StoredValue{send.state, tracktion::IDs::auxSendSliderPos, send.gainLevel.getDefault(), true};
}

void removeSend (tracktion::AuxSendPlugin& send)
{
    send.removeFromParent();
}

void removeSendsTo (tracktion::Edit& edit, int busNumber)
{
    for (auto* track : arrangementTracks (edit))
        while (auto* send = findSend (*track, busNumber))
        {
            const tracktion::Plugin::Ptr keepAlive = send;
            removeSend (*send);
        }
}

SendLevelSync::SendLevelSync (tracktion::Edit& editToSync)
    : edit (editToSync)
    , state (editToSync.state)
{
    state.addListener (this);
}

SendLevelSync::~SendLevelSync()
{
    state.removeListener (this);
}

void SendLevelSync::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    if (property != tracktion::IDs::auxSendSliderPos || !tree.hasType (tracktion::IDs::PLUGIN))
        return;

    // Tracktion's attached parameter does not take stored values over by itself (they could come from automation
    // or modifiers). T-077: values written back by automation are put back (AutomationState.h).
    if (auto plugin = edit.getPluginCache().getPluginFor (tree))
        if (auto* send = dynamic_cast<tracktion::AuxSendPlugin*> (plugin.get()))
            audio::storedValueChanged (*send->gain, send->gainLevel);
}
} // namespace vibe::model
