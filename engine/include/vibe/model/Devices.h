#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::model
{
/**
    Device (instrument/effect) helpers on a track's tracktion::PluginList (T-017).

    A device is a tracktion::Plugin in a track's plugin list; its id is the plugin's EditItemID (saved with the
    Edit). Devices are identified for clients by (kind, pluginId):
    | kind      | pluginId | Tracktion plugin type                        |
    |-----------|----------|----------------------------------------------|
    | "builtin" | "synth"  | vibe::audio::BuiltinSynthPlugin ("vibeSynth") |
    Later tasks add more built-in devices to the table and new kinds (e.g. VST3, T-040).

    project.get lists only devices from this table (in chain order); other plugins that a foreign Edit may
    contain (e.g. Tracktion's volume/pan or level meter) are not reported.

    Mutating functions record their changes in the Edit's UndoManager and do not validate their arguments
    (command handlers do). Message thread only.
*/

/** A device clients can add, by (kind, pluginId). */
struct BuiltinDeviceType
{
    std::string_view pluginId;   ///< e.g. "synth"
    std::string_view pluginType; ///< Tracktion plugin type (xmlTypeName)
    bool instrument = false;
    std::string_view name;   ///< display name in plugins.list (T-039), e.g. "Synth"
    std::string_view vendor; ///< manufacturer in plugins.list
};

/** All built-in devices clients can add. */
[[nodiscard]] const std::vector<BuiltinDeviceType>& builtinDeviceTypes();

/** The built-in device with this pluginId, or nullptr. */
[[nodiscard]] const BuiltinDeviceType* findBuiltinDevice (std::string_view pluginId);

/** The plugin as reported in project.get, or nullopt if it is not a device clients know (see above). */
[[nodiscard]] std::optional<schema::Device> toSchemaDevice (tracktion::Plugin& plugin);

/** The track's reported devices in chain order. */
[[nodiscard]] std::vector<schema::Device> deviceList (tracktion::AudioTrack& track);

/** The track's first instrument (any plugin that is a synth, reported or not), or nullptr. */
[[nodiscard]] tracktion::Plugin* findInstrument (tracktion::AudioTrack& track);

/** Creates a plugin of `pluginType` and inserts it at `index` of the track's plugin list. Throws
    std::runtime_error if Tracktion cannot create or insert it. */
tracktion::Plugin::Ptr insertDevice (tracktion::AudioTrack& track, std::string_view pluginType, int index);
} // namespace vibe::model
