#include "DeviceCommands.h"

#include "ChannelSupport.h"
#include "DeviceCommandSupport.h"
#include "GestureSupport.h"
#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/Sidechain.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/DevicePresets.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Layers.h"
#include "vibe/model/Master.h"
#include "vibe/model/Sidechain.h"
#include "vibe/model/Tracks.h"
#include "vibe/plugins/PluginCatalogue.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using channel_support::requireTrack;
using device_support::createDevice;
using device_support::invalidParam;
using device_support::requireCataloguePlugin;

model::DeviceLocation requireDevice (tracktion::Edit& edit, const std::string& deviceId)
{
    auto location = model::findDevice (edit, deviceId);
    if (!location)
        throw CommandFailure (ErrorCode::deviceNotFound, "No device with id \"" + deviceId + "\"",
                              nlohmann::json{{"deviceId", deviceId}});
    return *location;
}

schema::Device reported (tracktion::Plugin& plugin)
{
    auto device = model::toSchemaDevice (plugin);
    if (!device)
        throw std::runtime_error ("The plugin is not a known device");
    return std::move (*device);
}

/** The device chain of a track, or the master's for trackId "master" (T-049); track_not_found otherwise. */
tracktion::PluginList& requireChain (tracktion::Edit& edit, const std::string& trackId)
{
    if (model::isMasterId (trackId))
        return edit.getMasterPluginList();
    return requireTrack (edit, trackId).pluginList;
}

int deviceCount (tracktion::PluginList& chain)
{
    return static_cast<int> (model::devicePlugins (chain).size());
}

/** Lowest device index an effect may take: 1 behind an instrument (which stays first), else 0. */
int firstEffectIndex (tracktion::PluginList& chain)
{
    const auto devices = model::devicePlugins (chain);
    return !devices.empty() && model::isInstrumentDevice (*devices.front()) ? 1 : 0;
}

void registerAddInstrument (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceAddInstrument> (
        [] (CommandContext& context, const schema::DeviceAddInstrumentParams& params)
        {
            auto& edit = context.requireProject().edit();
            if (model::isMasterId (params.trackId))
                throw invalidParam ("params.trackId",
                                    "the master takes effects only (use device.addEffect); instruments can only be "
                                    "on MIDI tracks");
            auto& track = channel_support::requireChannel (edit, params.trackId); // T-138: or a layer
            if (audio::isInstrumentLayer (track))
            {
                if (model::isPluginOutput (track))
                    throw invalidParam ("params.trackId", "\"" + params.trackId +
                                                              "\" is a separate output of a VST3 instrument, which has "
                                                              "no instrument of its own");
            }
            else if (model::trackKind (track) != schema::TrackKind::midi)
                throw invalidParam ("params.trackId",
                                    "track \"" + params.trackId + "\" is " +
                                        (model::isGroup (track)                                   ? "a group"
                                         : model::trackKind (track) == schema::TrackKind::return_ ? "a return track"
                                                                                                  : "an audio track") +
                                        "; instruments can only be on MIDI tracks");

            if (!params.pluginId && params.kind && *params.kind != schema::DeviceKind::builtin)
                throw invalidParam ("params.kind", "kind \"" + nlohmann::json (*params.kind).get<std::string>() +
                                                       "\" needs a pluginId (from plugins.list)");

            const auto pluginId = params.pluginId.value_or ("synth");
            const auto entry = requireCataloguePlugin (context.engine(), pluginId, schema::PluginCategory::instrument);
            const auto kind = entry.vst3 ? schema::DeviceKind::vst3 : schema::DeviceKind::builtin;
            if (params.kind && *params.kind != kind)
                throw invalidParam ("params.kind", "\"" + pluginId + "\" is of kind \"" +
                                                       nlohmann::json (kind).get<std::string>() + "\", not \"" +
                                                       nlohmann::json (*params.kind).get<std::string>() + "\"");

            const auto plugin = createDevice (edit, entry);

            // One instrument per track: replace the current one in place (it is first in the chain).
            int index = 0;
            std::optional<std::string> replacedId;
            if (const tracktion::Plugin::Ptr previous = model::findInstrument (track))
            {
                const auto devices = model::devicePlugins (track);
                for (std::size_t i = 0; i < devices.size(); ++i)
                    if (devices[i] == previous.get())
                        index = static_cast<int> (i);
                replacedId = previous->itemID.toString().toStdString();
                model::removeDevice (*previous);
            }

            model::insertDevice (track, plugin, index);
            return schema::DeviceAddInstrumentResult{reported (*plugin), replacedId};
        });
}

void registerAddEffect (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceAddEffect> (
        [] (CommandContext& context, const schema::DeviceAddEffectParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& chain = requireChain (edit, params.trackId);
            const auto entry =
                requireCataloguePlugin (context.engine(), params.pluginId, schema::PluginCategory::effect);

            const auto count = deviceCount (chain);
            const auto first = firstEffectIndex (chain);
            const auto index = params.index.has_value() ? static_cast<int> (*params.index) : count;
            if (index < first || index > count)
                throw invalidParam ("params.index", "must be from " + std::to_string (first) + " to " +
                                                        std::to_string (count) + " (the track has " +
                                                        std::to_string (count) + " devices" +
                                                        (first > 0 ? "; its instrument stays first)" : ")"));

            const auto plugin = createDevice (edit, entry);
            model::insertDevice (chain, plugin, index);
            return schema::DeviceAddEffectResult{reported (*plugin), index};
        });
}

void registerRemove (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceRemove> (
        [] (CommandContext& context, const schema::DeviceRemoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto location = requireDevice (edit, params.deviceId);
            model::removeDevice (*location.plugin);
            return schema::DeviceRemoveResult{params.deviceId, location.trackId};
        });
}

void registerMove (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceMove> (
        [] (CommandContext& context, const schema::DeviceMoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto location = requireDevice (edit, params.deviceId);
            auto& chain = *location.chain;
            const auto count = deviceCount (chain);
            const auto index = static_cast<int> (params.index);
            if (index >= count)
                throw invalidParam ("params.index", "must be from 0 to " + std::to_string (count - 1) +
                                                        " (the track has " + std::to_string (count) + " devices)");

            const auto first = firstEffectIndex (chain);
            if (first > 0 && location.index == 0 && index != 0)
                throw invalidParam ("params.index", "the instrument stays first in the chain (index 0)");
            if (first > 0 && location.index != 0 && index == 0)
                throw invalidParam ("params.index", "must be from 1 to " + std::to_string (count - 1) +
                                                        ": the track's instrument stays first in the chain");

            model::moveDevice (chain, *location.plugin, index);
            return schema::DeviceMoveResult{reported (*location.plugin), index};
        });
}

void registerSetBypass (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceSetBypass> (
        [] (CommandContext& context, const schema::DeviceSetBypassParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto location = requireDevice (edit, params.deviceId);
            model::setDeviceBypassed (*location.plugin, params.bypassed);
            return schema::DeviceSetBypassResult{reported (*location.plugin)};
        });
}

/** The source for a sidechain of the device: exists and makes no feedback loop. */
tracktion::Track& requireSidechainSource (tracktion::Edit& edit, const model::DeviceLocation& device,
                                          const std::string& sourceId)
{
    constexpr auto path = "params.sourceTrackId";
    if (model::isMasterId (sourceId))
        throw invalidParam (path,
                            "the master cannot be a source: it gets the signal of every track, so this would be a "
                            "feedback loop");
    auto* source = model::findSidechainSource (edit, sourceId);
    if (source == nullptr)
        throw channel_support::noSuchTrack (edit, sourceId, path);
    if (source == device.track)
        throw invalidParam (path,
                            "the device is on this track itself; choose another track, or null to make the device "
                            "react to its own track");
    if (model::signalReaches (device.track, source))
        throw invalidParam (path, "\"" + source->getName().toStdString() +
                                      "\" gets the signal of the device's track (as its group, through a send or "
                                      "through another sidechain), so this would be a feedback loop");
    return *source;
}

void registerSetSidechain (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceSetSidechain> (
        [] (CommandContext& context, const schema::DeviceSetSidechainParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto location = requireDevice (edit, params.deviceId);
            if (!params.sourceTrackId)
                throw invalidParam ("params.sourceTrackId",
                                    "is missing: give the id of a track to listen to, or null to remove the sidechain");
            tracktion::Track* source = nullptr;
            if (const auto& sourceId = *params.sourceTrackId)
            {
                if (!canTakeSidechain (*location.plugin))
                    throw CommandFailure (
                        ErrorCode::notSupported,
                        "Device \"" + location.plugin->getName().toStdString() +
                            "\" has no sidechain input (project.get shows supportsSidechain on devices "
                            "that have one, e.g. the built-in \"compressor\")",
                        nlohmann::json{{"reason", "no_sidechain_input"}, {"deviceId", params.deviceId}});
                source = &requireSidechainSource (edit, location, *sourceId);
            }
            model::setSidechainSource (*location.plugin, source);
            return schema::DeviceSetSidechainResult{reported (*location.plugin)};
        });
}

schema::DeviceParameter requireParameter (tracktion::Plugin& plugin, const std::string& parameterId)
{
    return device_support::requireParameter (plugin, parameterId, "params.parameterId");
}

void registerListParameters (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceListParameters> (
        [] (CommandContext& context, const schema::DeviceListParametersParams& params)
        {
            const auto location = requireDevice (context.requireProject().edit(), params.deviceId);
            return schema::DeviceListParametersResult{params.deviceId, model::deviceParameters (*location.plugin)};
        });
}

void registerGetParameter (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceGetParameter> (
        [] (CommandContext& context, const schema::DeviceGetParameterParams& params)
        {
            const auto location = requireDevice (context.requireProject().edit(), params.deviceId);
            return schema::DeviceGetParameterResult{requireParameter (*location.plugin, params.parameterId)};
        });
}

void registerSetParameter (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceSetParameter> (
        [] (CommandContext& context, const schema::DeviceSetParameterParams& params)
        {
            const auto location = requireDevice (context.requireProject().edit(), params.deviceId);
            auto& plugin = *location.plugin;
            requireParameter (plugin, params.parameterId); // invalid_params for an unknown id

            // T-044: a change the plugin's editor window already made restores the gesture's start on undo.
            // T-101: an optional `gesture` applies the value live.
            gesture_support::applyChange (
                context, params.gesture, sc::DeviceSetParameter::name,
                "device:" + params.deviceId + ":" + params.parameterId,
                [&] { return model::parameterUndoRecorder (plugin, params.parameterId); },
                [&] (model::ChangeMode mode)
                {
                    device_support::setParameter (
                        plugin, params.parameterId, params.value_, params.normalized, params.text, "params",
                        [&] { return context.takeParameterGestureStart (params.deviceId, params.parameterId); }, mode);
                });
            return schema::DeviceSetParameterResult{requireParameter (plugin, params.parameterId)};
        });
}
void registerListPresets (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceListPresets> (
        [] (CommandContext& context, const schema::DeviceListPresetsParams& params)
        {
            const auto location = requireDevice (context.requireProject().edit(), params.deviceId);
            return schema::DeviceListPresetsResult{params.deviceId,
                                                   model::devicePresets (*location.plugin, context.vst3PresetRoots())};
        });
}

void registerLoadPreset (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceLoadPreset> (
        [] (CommandContext& context, const schema::DeviceLoadPresetParams& params)
        {
            const auto location = requireDevice (context.requireProject().edit(), params.deviceId);
            auto& plugin = *location.plugin;
            const auto preset =
                device_support::requirePreset (plugin, params.presetId, context.vst3PresetRoots(), "params.presetId");
            if (!model::loadDevicePreset (plugin, preset))
                throw invalidParam ("params.presetId", "the device could not load preset \"" + preset.name + "\"");
            return schema::DeviceLoadPresetResult{params.deviceId, preset};
        });
}
} // namespace

void registerDeviceCommands (CommandDispatcher& dispatcher)
{
    registerAddInstrument (dispatcher);
    registerAddEffect (dispatcher);
    registerRemove (dispatcher);
    registerMove (dispatcher);
    registerSetBypass (dispatcher);
    registerSetSidechain (dispatcher);
    registerListParameters (dispatcher);
    registerGetParameter (dispatcher);
    registerSetParameter (dispatcher);
    registerListPresets (dispatcher);
    registerLoadPreset (dispatcher);
}
} // namespace vibe::commands
