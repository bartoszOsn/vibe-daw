#include "vibe/model/Layers.h"

#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Automation.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <stdexcept>

namespace vibe::model
{
namespace
{
/** A new layer without devices. */
tracktion::AudioTrack& insertLayer (tracktion::AudioTrack& track, const juce::String& name, int index)
{
    // Build the complete state first, so inserting it is a single undoable action.
    juce::ValueTree state (tracktion::IDs::TRACK);
    state.setProperty (tracktion::IDs::name, name, nullptr);
    state.appendChild (audio::TrackFaderPlugin::create(), nullptr);

    const auto layers = rackLayers (track);
    jassert (index >= 0 && index <= static_cast<int> (layers.size()));
    const auto preceding = index < static_cast<int> (layers.size())
                               ? layers[static_cast<std::size_t> (index)]->state.getSibling (-1)
                               : track.state.getChild (track.state.getNumChildren() - 1);
    const auto inserted = track.edit.insertTrack (state, track.state, preceding, nullptr);
    auto* layer = dynamic_cast<tracktion::AudioTrack*> (inserted.get());
    if (layer == nullptr)
        throw std::runtime_error ("Tracktion did not create the layer");
    return *layer;
}

std::string idOf (const tracktion::Track& track)
{
    return track.itemID.toString().toStdString();
}
} // namespace

bool isPluginOutput (const tracktion::Track& layer)
{
    return layer.state.hasProperty (audio::outputBusProperty());
}

bool hasRack (tracktion::Track& track)
{
    return dynamic_cast<audio::InstrumentRackPlugin*> (findInstrument (track)) != nullptr;
}

tracktion::AudioTrack& trackOfLayer (const tracktion::Track& layer)
{
    auto* track = dynamic_cast<tracktion::AudioTrack*> (layer.getParentTrack());
    if (track == nullptr)
        throw std::runtime_error ("The channel is not a layer");
    return audio::isInstrumentLayer (*track) ? trackOfLayer (*track) : *track;
}

std::vector<tracktion::AudioTrack*> allLayers (const tracktion::Track& channel)
{
    std::vector<tracktion::AudioTrack*> result;
    for (auto* layer : audio::instrumentLayers (channel))
    {
        result.push_back (layer);
        const auto inside = allLayers (*layer);
        result.insert (result.end(), inside.begin(), inside.end());
    }
    return result;
}

std::vector<tracktion::AudioTrack*> layerSiblings (const tracktion::Track& layer)
{
    std::vector<tracktion::AudioTrack*> result;
    if (const auto* parent = layer.getParentTrack())
        for (auto* other : audio::instrumentLayers (*parent))
            if (isPluginOutput (*other) == isPluginOutput (layer))
                result.push_back (other);
    return result;
}

std::vector<tracktion::AudioTrack*> rackLayers (const tracktion::Track& track)
{
    std::vector<tracktion::AudioTrack*> result;
    for (auto* layer : audio::instrumentLayers (track))
        if (!isPluginOutput (*layer))
            result.push_back (layer);
    return result;
}

int layerCount (tracktion::Edit& edit)
{
    return displayChannels (edit).size() - displayTracks (edit).size();
}

schema::Layer toSchemaLayer (tracktion::Track& layer)
{
    schema::Layer result;
    result.id = idOf (layer);
    result.name = layer.getName().toStdString();
    result.kind = schema::LayerKind::layer;
    if (isPluginOutput (layer))
    {
        result.kind = schema::LayerKind::output;
        result.outputIndex = static_cast<int> (layer.state[audio::outputBusProperty()]);
        if (const auto* parent = layer.getParentTrack(); parent != nullptr && audio::isInstrumentLayer (*parent))
            result.outputOf = idOf (*parent);
    }
    result.devices = deviceList (layer);
    result.volumeDb = reportedMixerValue (trackVolumeDb (layer));
    result.pan = reportedMixerValue (trackPan (layer));
    result.muted = isTrackMuted (layer);
    result.soloed = isTrackSoloed (layer);
    result.sends = sendList (layer);
    result.automation = automationSummary (layer.edit, &layer);
    return result;
}

std::vector<schema::Layer> layerList (tracktion::Track& track)
{
    std::vector<schema::Layer> result;
    for (auto* layer : allLayers (track))
        result.push_back (toSchemaLayer (*layer));
    return result;
}

juce::String defaultLayerName (const tracktion::Plugin& instrument)
{
    const auto name = instrument.getName().trim().substring (0, maxTrackNameLength);
    return trackNameProblem (name, schema::TrackKind::midi) ? juce::String ("Layer") : name;
}

NewRack createRack (tracktion::AudioTrack& track, const juce::String& layerName)
{
    auto& edit = track.edit;
    const auto rack = createBuiltinDevice (edit, *findBuiltinDevice (rackPluginId));
    const tracktion::Plugin::Ptr instrument = findInstrument (track);
    if (instrument == nullptr)
    {
        insertDevice (track, rack, 0);
        return {rack.get(), nullptr};
    }

    const auto devices = devicePlugins (track);
    const auto place =
        static_cast<int> (std::find (devices.begin(), devices.end(), instrument.get()) - devices.begin());
    std::vector<tracktion::Track::Ptr> outputs; // kept alive while they are out of the tree, see groupTracks()
    for (auto* output : audio::instrumentLayers (track))
        outputs.emplace_back (output);

    auto& layer = insertLayer (track, layerName, 0);
    storePluginStateOutsideUndo (*instrument); // as removeDevice(): undo brings it back as it is now
    instrument->removeFromParent();
    insertDevice (layer, instrument, 0);
    auto* undoManager = &edit.getUndoManager();
    for (const auto& output : outputs)
    {
        track.state.removeChild (output->state, undoManager);
        layer.state.appendChild (output->state, undoManager);
    }
    insertDevice (track, rack, place);
    return {rack.get(), &layer};
}

tracktion::AudioTrack& addLayer (tracktion::AudioTrack& track, const tracktion::Plugin::Ptr& instrument,
                                 const juce::String& name, int index)
{
    auto& layer = insertLayer (track, name, index);
    insertDevice (layer, instrument, 0);
    return layer;
}

void moveLayer (tracktion::Track& layer, int index)
{
    const auto siblings = layerSiblings (layer);
    jassert (index >= 0 && index < static_cast<int> (siblings.size()));
    const auto* target = siblings[static_cast<std::size_t> (index)];
    if (target == &layer)
        return;
    // As moveDevice(): in front of the target when moving up, behind it when moving down.
    auto parent = layer.state.getParent();
    parent.moveChild (parent.indexOf (layer.state), parent.indexOf (target->state), &layer.edit.getUndoManager());
}
} // namespace vibe::model
