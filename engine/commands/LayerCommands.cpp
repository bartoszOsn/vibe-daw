#include "LayerCommands.h"

#include "ChannelSupport.h"
#include "DeviceCommandSupport.h"
#include "GestureSupport.h"

#include "vibe/audio/InstrumentLayers.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Layers.h"
#include "vibe/model/Master.h"
#include "vibe/model/TrackCopies.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using device_support::invalidParam;

std::string idOf (const tracktion::Track& track)
{
    return track.itemID.toString().toStdString();
}

/** The MIDI track of a rack command. */
tracktion::AudioTrack& requireMidiTrack (tracktion::Edit& edit, const std::string& trackId)
{
    constexpr auto path = "params.trackId";
    if (model::isMasterId (trackId))
        throw invalidParam (path, "the master has no instrument; racks can only be on MIDI tracks");
    auto& track = channel_support::requireTrack (edit, trackId);
    auto* midiTrack = dynamic_cast<tracktion::AudioTrack*> (&track);
    if (midiTrack == nullptr || model::trackKind (track) != schema::TrackKind::midi)
        throw invalidParam (path, "track \"" + trackId + "\" is of kind \"" +
                                      nlohmann::json (model::trackKind (track)).get<std::string>() +
                                      "\"; racks can only be on MIDI tracks");
    return *midiTrack;
}

/** The layer or output `layerId`: track_not_found, or invalid_params for a track. */
tracktion::AudioTrack& requireLayer (tracktion::Edit& edit, const std::string& layerId)
{
    auto* channel = model::isMasterId (layerId) ? nullptr : model::findChannel (edit, layerId);
    if (channel == nullptr)
        throw CommandFailure (ErrorCode::trackNotFound, "No layer with id \"" + layerId + "\"",
                              nlohmann::json{{"layerId", layerId}});
    auto* layer = dynamic_cast<tracktion::AudioTrack*> (channel);
    if (layer == nullptr || !audio::isInstrumentLayer (*layer))
        throw invalidParam ("params.layerId", "\"" + layerId + "\" is a track, not a layer (see Track.layers)");
    return *layer;
}

/** requireLayer(), but not a separate output. */
tracktion::AudioTrack& requireRackLayer (tracktion::Edit& edit, const std::string& layerId)
{
    auto& layer = requireLayer (edit, layerId);
    if (model::isPluginOutput (layer))
        throw invalidParam ("params.layerId", "\"" + layerId +
                                                  "\" is a separate output of a VST3 instrument, which comes and goes "
                                                  "with the instrument; use the layer or track that holds it");
    return layer;
}

/** The project has room for `added` more layers and outputs, all on `track`. */
void requireRoomForLayers (const tracktion::AudioTrack& track, int added)
{
    const auto check = [added] (int present, int limit, const std::string& where)
    {
        if (present + added > limit)
            throw CommandFailure (ErrorCode::limitExceeded,
                                  where + " has no room for " + std::to_string (added) + " more layer(s) (at most " +
                                      std::to_string (limit) + ")",
                                  nlohmann::json{{"what", "layers"}, {"limit", limit}});
    };
    check (static_cast<int> (model::allLayers (track).size()), model::maxLayersPerTrack, "The track");
    check (model::layerCount (track.edit), model::maxLayersPerProject, "The project");
}

juce::String requireValidName (const std::string& name)
{
    const auto text = juce::String::fromUTF8 (name.data(), static_cast<int> (name.size()));
    if (const auto problem = model::trackNameProblem (text, schema::TrackKind::midi))
        throw invalidParam ("params.name", *problem);
    return text;
}

int requireIndex (std::int64_t index, int highest)
{
    if (index < 0 || index > highest)
        throw invalidParam ("params.index",
                            "must be from 0 to " + std::to_string (highest) + " (got " + std::to_string (index) + ")");
    return static_cast<int> (index);
}

schema::RackCreateResult createRack (CommandContext& context, const schema::RackCreateParams& params)
{
    auto& edit = context.requireProject().edit();
    auto& track = requireMidiTrack (edit, params.trackId);
    if (model::hasRack (track))
        throw invalidParam ("params.trackId", "track \"" + params.trackId + "\" already has a rack (use layer.add)");

    juce::String name;
    if (const auto* instrument = model::findInstrument (track))
    {
        name = params.name ? requireValidName (*params.name) : model::defaultLayerName (*instrument);
        requireRoomForLayers (track, 1);
    }
    else
    {
        if (params.name)
            throw invalidParam ("params.name", "the track has no instrument, so the rack has no layer to name yet");
        if (const auto limit = edit.engine.getEngineBehaviour().getEditLimits().maxPluginsOnTrack;
            track.pluginList.size() >= limit)
            throw CommandFailure (ErrorCode::limitExceeded,
                                  "Track \"" + params.trackId + "\" cannot hold a rack too (at most " +
                                      std::to_string (limit) + " devices, sends and fader per track)",
                                  nlohmann::json{{"what", "plugins"}, {"limit", limit}});
    }

    const auto created = model::createRack (track, name);
    schema::RackCreateResult result;
    result.track = model::toSchemaTrack (track);
    result.deviceId = created.rack->itemID.toString().toStdString();
    if (created.layer != nullptr)
        result.layerId = idOf (*created.layer);
    return result;
}

schema::LayerAddResult addLayer (CommandContext& context, const schema::LayerAddParams& params)
{
    auto& edit = context.requireProject().edit();
    auto& track = requireMidiTrack (edit, params.trackId);
    if (!model::hasRack (track))
        throw invalidParam ("params.trackId",
                            "track \"" + params.trackId + "\" has no rack (make one with rack.create)");
    requireRoomForLayers (track, 1);
    const auto count = static_cast<int> (model::rackLayers (track).size());
    const auto index = params.index ? requireIndex (*params.index, count) : count;
    const auto name = params.name ? std::optional (requireValidName (*params.name)) : std::nullopt;
    const auto entry = device_support::requireCataloguePlugin (context.engine(), params.pluginId.value_or ("synth"),
                                                               schema::PluginCategory::instrument);

    const auto instrument = device_support::createDevice (edit, entry);
    auto& layer = model::addLayer (track, instrument, name ? *name : model::defaultLayerName (*instrument), index);
    return {params.trackId, model::toSchemaLayer (layer)};
}

schema::LayerDuplicateResult duplicateLayer (CommandContext& context, const schema::LayerDuplicateParams& params)
{
    auto& edit = context.requireProject().edit();
    auto& layer = requireRackLayer (edit, params.layerId);
    auto& track = model::trackOfLayer (layer);
    requireRoomForLayers (track, 1 + static_cast<int> (model::allLayers (layer).size()));
    const auto copies = model::duplicateTracks (edit, {&layer});
    return {idOf (track), model::toSchemaLayer (*copies.front())};
}

schema::LayerUpdateResult updateLayer (CommandContext& context, const schema::LayerUpdateParams& params)
{
    auto& edit = context.requireProject().edit();
    auto& layer = requireLayer (edit, params.layerId);
    const auto name = params.name ? std::optional (requireValidName (*params.name)) : std::nullopt;
    gesture_support::applyChange (
        context, params.gesture, sc::LayerUpdate::name, "layer:" + params.layerId,
        [&]
        {
            return model::storedValuesUndoRecorder (
                edit, {model::StoredValue{layer.state, tracktion::IDs::name, juce::String()}});
        },
        [&] (model::ChangeMode mode)
        {
            if (name)
                layer.state.setProperty (tracktion::IDs::name, *name, model::undoManagerFor (edit, mode));
        });
    return {idOf (model::trackOfLayer (layer)), model::toSchemaLayer (layer)};
}
} // namespace

void registerLayerCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::RackCreate> (createRack);
    dispatcher.registerHandler<sc::LayerAdd> (addLayer);
    dispatcher.registerHandler<sc::LayerDuplicate> (duplicateLayer);
    dispatcher.registerHandler<sc::LayerUpdate> (updateLayer);

    dispatcher.registerHandler<sc::LayerRemove> (
        [] (CommandContext& context, const schema::LayerRemoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& layer = requireRackLayer (edit, params.layerId);
            const auto trackId = idOf (model::trackOfLayer (layer));
            model::deleteTrack (edit, layer);
            return schema::LayerRemoveResult{trackId, params.layerId};
        });

    dispatcher.registerHandler<sc::LayerMove> (
        [] (CommandContext& context, const schema::LayerMoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& layer = requireLayer (edit, params.layerId);
            const auto count = static_cast<int> (model::layerSiblings (layer).size());
            model::moveLayer (layer, requireIndex (params.index, count - 1));
            schema::LayerMoveResult result;
            result.trackId = idOf (model::trackOfLayer (layer));
            for (const auto* sibling : model::layerSiblings (layer))
                result.layerIds.push_back (idOf (*sibling));
            return result;
        });
}
} // namespace vibe::commands
