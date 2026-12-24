#pragma once

#include "vibe/commands/CommandResult.h"
#include "vibe/model/LiveChanges.h"
#include "vibe/plugins/PluginCatalogue.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace vibe::commands::device_support
{
/** Helpers shared by the device command handlers (DeviceCommands.cpp) and analysis.audition (AuditionCommands.cpp,
    T-065), which builds a device in a temporary edit. Each throws a CommandFailure with the documented error code. */

/** invalid_params with data.path = `path` and message "<path>: <reason>". */
CommandFailure invalidParam (const std::string& path, const std::string& reason);

/** The catalogue ids of the given category (or of every plugin), quoted and comma-separated, for error messages. */
std::string catalogueIds (tracktion::Engine& engine, std::optional<schema::PluginCategory> category);

/** The catalogue entry of `pluginId` if it is of `category`; invalid_params (params.pluginId) otherwise. */
plugins::CatalogueEntry requireCataloguePlugin (tracktion::Engine& engine, const std::string& pluginId,
                                                schema::PluginCategory category);

/** The catalogue entry of `pluginId` of any category; invalid_params (params.pluginId) for an unknown id. */
plugins::CatalogueEntry requireAnyCataloguePlugin (tracktion::Engine& engine, const std::string& pluginId);

/** Creates (does not insert) the device of a catalogue entry in `edit`; VST3 plugins are loaded here (not_found if the
    plugin file is gone, internal_error if it cannot be loaded). */
tracktion::Plugin::Ptr createDevice (tracktion::Edit& edit, const plugins::CatalogueEntry& entry);

/** The device's parameter as reported; invalid_params (`path`) for an unknown id. */
schema::DeviceParameter requireParameter (tracktion::Plugin& plugin, const std::string& parameterId,
                                          const std::string& path);

/**
    Sets a parameter as device.setParameter does: exactly one of `value` (plain), `normalized` (0..1) or `text`
    (T-126), validated against the parameter; errors are invalid_params at `pathPrefix` + ".value" / ".normalized" /
    ".text", and at ".value" if not exactly one is given (the parameter must
    exist, see requireParameter). `undoFrom` is asked (only for a valid normalized change) for the value the undo
    action restores (T-044 gestures); may be empty. `mode` ChangeMode::live (T-101) sets the value without recording
    anything (`undoFrom` is not asked).
*/
void setParameter (tracktion::Plugin& plugin, const std::string& parameterId, std::optional<double> value,
                   std::optional<double> normalized, const std::optional<std::string>& text,
                   const std::string& pathPrefix, const std::function<std::optional<float>()>& undoFrom = {},
                   model::ChangeMode mode = model::ChangeMode::undoable);

/** The device's preset with this id (as device.loadPreset accepts it): invalid_params at `path` if the device has
    no such preset, not_found for a preset file inside the plugin's preset folders that no longer exists. */
schema::DevicePreset requirePreset (tracktion::Plugin& plugin, const std::string& presetId,
                                    const std::vector<juce::File>& presetRoots, const std::string& path);
} // namespace vibe::commands::device_support
