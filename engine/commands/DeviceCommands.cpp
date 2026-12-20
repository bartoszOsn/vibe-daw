#include "DeviceCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/DevicePresets.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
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

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

tracktion::AudioTrack& requireTrack (tracktion::Edit& edit, const std::string& trackId)
{
    auto* track = model::findTrack (edit, trackId);
    if (track == nullptr)
        throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                              nlohmann::json{{"trackId", trackId}});
    return *track;
}

model::DeviceLocation requireDevice (tracktion::Edit& edit, const std::string& deviceId)
{
    auto location = model::findDevice (edit, deviceId);
    if (!location)
        throw CommandFailure (ErrorCode::deviceNotFound, "No device with id \"" + deviceId + "\"",
                              nlohmann::json{{"deviceId", deviceId}});
    return *location;
}

/** The catalogue ids of the given category, quoted and comma-separated, for error messages. */
std::string catalogueIds (tracktion::Engine& engine, schema::PluginCategory category)
{
    std::string ids;
    for (const auto& info : plugins::listPlugins (engine))
    {
        if (info.category != category)
            continue;
        if (!ids.empty())
            ids += ", ";
        ids += "\"" + info.id + "\"";
    }
    return ids.empty() ? "none" : ids;
}

/** The catalogue entry of `pluginId` if it is of `category`; invalid_params (params.pluginId) otherwise. */
plugins::CatalogueEntry requireCataloguePlugin (tracktion::Engine& engine, const std::string& pluginId,
                                                schema::PluginCategory category)
{
    const bool wantInstrument = category == schema::PluginCategory::instrument;
    const std::string what = wantInstrument ? "instrument" : "effect";
    auto entry = plugins::findPlugin (engine, pluginId);
    if (!entry)
        throw invalidParam ("params.pluginId", "unknown " + what + " \"" + pluginId +
                                                   "\" (not in plugins.list; scan new VST3 plugins with "
                                                   "plugins.scan); available: " +
                                                   catalogueIds (engine, category));
    if (entry->info.category != category)
        throw invalidParam ("params.pluginId",
                            "\"" + pluginId + "\" is " + (wantInstrument ? "an effect" : "an instrument") +
                                ", not an " + what +
                                (wantInstrument ? " (use device.addEffect)" : " (use device.addInstrument)") +
                                "; available: " + catalogueIds (engine, category));
    return *entry;
}

/** Creates the device of a catalogue entry (VST3 plugins are loaded here). */
tracktion::Plugin::Ptr createDevice (tracktion::Edit& edit, const plugins::CatalogueEntry& entry)
{
    if (!entry.vst3)
    {
        const auto* type = model::findBuiltinDevice (entry.info.id);
        if (type == nullptr)
            throw std::runtime_error ("Built-in device \"" + entry.info.id + "\" is not in the device table");
        return model::createBuiltinDevice (edit, *type);
    }

    if (const auto path = entry.info.path.value_or (""); !path.empty() && !juce::File (path).exists())
        throw CommandFailure (ErrorCode::notFound,
                              "The plugin file of \"" + entry.info.name + "\" (" + entry.info.id +
                                  ") no longer exists; run plugins.scan to update the catalogue: " + path,
                              nlohmann::json{{"path", path}});
    try
    {
        return model::createVst3Device (edit, *entry.vst3);
    }
    catch (const std::runtime_error& error)
    {
        throw CommandFailure (ErrorCode::internalError, error.what(), nlohmann::json{{"pluginId", entry.info.id}});
    }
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
            auto& track = requireTrack (edit, params.trackId);
            if (model::trackKind (track) != schema::TrackKind::midi)
                throw invalidParam (
                    "params.trackId",
                    "track \"" + params.trackId + "\" is " +
                        (model::trackKind (track) == schema::TrackKind::return_ ? "a return" : "an audio") +
                        " track; instruments can only be on MIDI tracks");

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
/** The device's parameter as reported; invalid_params (params.parameterId) for an unknown id. */
schema::DeviceParameter requireParameter (tracktion::Plugin& plugin, const std::string& parameterId)
{
    auto parameter = model::deviceParameter (plugin, parameterId);
    if (!parameter)
        throw invalidParam ("params.parameterId", "the device has no parameter \"" + parameterId +
                                                      "\" (see device.listParameters); its parameters: " +
                                                      model::deviceParameterIds (plugin));
    return std::move (*parameter);
}

std::string number (double value)
{
    return juce::String (value).toStdString();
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
            const auto parameter = requireParameter (plugin, params.parameterId);

            if (params.value_.has_value() == params.normalized.has_value())
                throw invalidParam ("params.value", "give exactly one of value (plain value in the parameter's unit) "
                                                    "or normalized (0..1)");

            float normalized = 0.0f;
            if (params.normalized)
            {
                const auto value = *params.normalized;
                if (!std::isfinite (value) || value < 0.0 || value > 1.0)
                    throw invalidParam ("params.normalized", "must be from 0 to 1 (got " + number (value) + ")");
                normalized = static_cast<float> (value);
            }
            else
            {
                const auto value = *params.value_;
                if (!parameter.value_ || !parameter.minValue || !parameter.maxValue)
                    throw invalidParam ("params.value", "parameter \"" + parameter.name +
                                                            "\" has no plain value (its display text is \"" +
                                                            parameter.text + "\"); use normalized (0..1)");
                const auto low = std::min (*parameter.minValue, *parameter.maxValue);
                const auto high = std::max (*parameter.minValue, *parameter.maxValue);
                if (!std::isfinite (value) || value < low || value > high)
                    throw invalidParam ("params.value", "must be from " + number (low) + " to " + number (high) +
                                                            (parameter.unit.empty() ? "" : " " + parameter.unit) +
                                                            " (got " + number (value) + ")");
                if (!model::normalizedForPlainValue (plugin, params.parameterId, value))
                    throw invalidParam (
                        "params.value",
                        "parameter \"" + parameter.name + "\" cannot be set to the plain value " + number (value) +
                            " exactly (the device does not show the converted value as " + number (value) +
                            (parameter.unit.empty() ? "" : " " + parameter.unit) + "); use normalized (0..1)");
                if (!model::setDeviceParameterValue (plugin, params.parameterId, value))
                    throw std::runtime_error ("Parameter " + params.parameterId + " disappeared");
                return schema::DeviceSetParameterResult{requireParameter (plugin, params.parameterId)};
            }

            // T-044: a change the plugin's editor window already made restores the gesture's start on undo.
            const auto gestureStart = context.takeParameterGestureStart (params.deviceId, params.parameterId);
            if (!model::setDeviceParameter (plugin, params.parameterId, normalized, gestureStart))
                throw std::runtime_error ("Parameter " + params.parameterId + " disappeared");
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
            constexpr std::string_view programPrefix = "program:";
            constexpr std::string_view filePrefix = "file:";
            const bool isProgram = params.presetId.starts_with (programPrefix);
            const bool isFile = params.presetId.starts_with (filePrefix);

            // Only file ids need the preset folders scanned; program ids are resolved from the plugin alone.
            const auto presets = isProgram ? model::deviceProgramPresets (plugin)
                                 : isFile  ? model::devicePresetFiles (plugin, context.vst3PresetRoots())
                                           : std::vector<schema::DevicePreset>{};
            const auto preset = std::find_if (presets.begin(), presets.end(),
                                              [&params] (const auto& p) { return p.id == params.presetId; });
            if (preset == presets.end())
            {
                if (isFile)
                {
                    // not_found only inside the plugin's preset folders, so the error does not tell whether some
                    // other file on disk exists.
                    const auto path = params.presetId.substr (filePrefix.size());
                    const auto name = juce::String::fromUTF8 (path.c_str());
                    if (juce::File::isAbsolutePath (name) && !juce::File (name).existsAsFile() &&
                        model::isInDevicePresetFolders (plugin, context.vst3PresetRoots(), juce::File (name)))
                        throw CommandFailure (ErrorCode::notFound,
                                              "The preset file no longer exists: " + path + " (see device.listPresets)",
                                              nlohmann::json{{"path", path}});
                }
                std::string ids;
                for (const auto& p : model::devicePresets (plugin, context.vst3PresetRoots()))
                    ids += (ids.empty() ? "" : ", ") + ("\"" + p.id + "\" (" + p.name + ")");
                throw invalidParam ("params.presetId",
                                    "the device has no preset \"" + params.presetId +
                                        "\" (see device.listPresets; a preset file must be in the plugin's VST3 "
                                        "preset folder and made for this plugin); its presets: " +
                                        (ids.empty() ? "none" : ids));
            }
            if (!model::loadDevicePreset (plugin, *preset))
                throw invalidParam ("params.presetId", "the device could not load preset \"" + preset->name + "\"");
            return schema::DeviceLoadPresetResult{params.deviceId, *preset};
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
    registerListParameters (dispatcher);
    registerGetParameter (dispatcher);
    registerSetParameter (dispatcher);
    registerListPresets (dispatcher);
    registerLoadPreset (dispatcher);
}
} // namespace vibe::commands
