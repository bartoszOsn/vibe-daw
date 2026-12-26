#pragma once

#include "vibe/model/BuiltinPresets.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::model
{
// The device table below is wider than the column limit.
// clang-format off
/**
    Device chain helpers on a track's tracktion::PluginList (T-017, T-040) or the Edit's master plugin list (the
    master's device chain, T-049, see Master.h).

    A device is a tracktion::Plugin in a track's plugin list; its id is the plugin's EditItemID (saved with the
    Edit). Devices are identified for clients by their plugin catalogue id (plugins.list, T-039):
    | kind      | pluginId          | Tracktion plugin                                        |
    |-----------|-------------------|---------------------------------------------------------|
    | "builtin" | "synth"           | vibe::audio::BuiltinSynthPlugin ("vibeSynth")           |
    | "builtin" | "sampler"         | vibe::audio::BuiltinSamplerPlugin ("vibeSampler", T-045) |
    | "builtin" | "drumSynth"       | vibe::audio::BuiltinDrumSynthPlugin ("vibeDrumSynth", T-144) |
    | "builtin" | "rack"            | vibe::audio::InstrumentRackPlugin ("vibeRack", T-138), see Layers.h |
    | "builtin" | "eq", "compressor", "reverb", "delay", "chorus", "filter" | built-in effects (BuiltinEffects.h, T-046) |
    | "vst3"    | "vst3:<8 hex>"    | tracktion::ExternalPlugin hosting a VST3 plugin          |
    Later tasks add more built-in devices to the table.

    The device chain (project.get `devices`) lists only these plugins, in plugin-list order; device indexes count
    only them. Other plugins are not reported and keep their place: the track's fader (TrackFaderPlugin, always
    the last plugin, ADR-057, except for post-fader sends), sends and returns (Sends.h, T-048) and whatever a
    foreign Edit may contain (e.g. Tracktion's volume/pan or level meter). A MIDI track's instrument (a reported
    device that is an instrument) is kept first in the chain by the command handlers. The master's chain holds
    effects only; its pan fader (a TrackFaderPlugin) is last there too.

    Mutating functions record their changes in the Edit's UndoManager and do not validate their arguments
    (command handlers do). Message thread only.
*/
// clang-format on

/** A readable parameter id for a built-in device whose Tracktion parameter ids are not readable (T-046: the EQ,
    Tracktion's EqualiserPlugin, has ids like "Low-pass freq"), with the unit and type Tracktion does not report. */
struct BuiltinParameterId
{
    std::string_view id;                                            ///< reported id, e.g. "lowShelfFreq"
    std::string_view tracktionId;                                   ///< tracktion::AutomatableParameter::paramID
    std::string_view unit;                                          ///< e.g. "Hz"; "" for none
    schema::ParameterType type = schema::ParameterType::continuous; ///< T-126
};

/** `pluginId` of a rack (T-138, Layers.h). It is an instrument, but not in the catalogue: only rack.create makes one.
 */
inline constexpr std::string_view rackPluginId = "rack";

/** Catalogue id of the built-in drum synth (T-144). */
inline constexpr std::string_view drumSynthPluginId = "drumSynth";

/** A built-in device, by pluginId. */
struct BuiltinDeviceType
{
    std::string_view pluginId;   ///< e.g. "synth"
    std::string_view pluginType; ///< Tracktion plugin type (xmlTypeName)
    bool instrument = false;
    std::string_view name;   ///< display name in plugins.list (T-039), e.g. "Synth"
    std::string_view vendor; ///< manufacturer in plugins.list
    /** If not empty: the only parameters reported (in this order) and their readable ids (DeviceParameters.h).
        Empty: every automatable parameter, by its own paramID. */
    std::span<const BuiltinParameterId> parameterIds{};
    std::span<const BuiltinPreset> presets{}; ///< factory presets (T-128, DevicePresets.h)
    bool inCatalogue = true;                  ///< clients can add it (plugins.list)
};

/** All built-in devices. */
[[nodiscard]] const std::vector<BuiltinDeviceType>& builtinDeviceTypes();

/** The built-in device type of a plugin (by its Tracktion type), or nullptr. */
[[nodiscard]] const BuiltinDeviceType* builtinDeviceTypeOf (tracktion::Plugin& plugin);

/** The built-in device with this pluginId, or nullptr. */
[[nodiscard]] const BuiltinDeviceType* findBuiltinDevice (std::string_view pluginId);

/** Catalogue id of a VST3 plugin: "vst3:" + the 8 lowercase hex digits of its juce::PluginDescription::uniqueId. */
[[nodiscard]] std::string vst3PluginId (int uniqueId);

/** True if the plugin is a device (reported in project.get): a built-in device or a VST3 plugin. */
[[nodiscard]] bool isDevice (tracktion::Plugin& plugin);

/** The plugin as reported in project.get, or nullopt if it is not a device (see above). */
[[nodiscard]] std::optional<schema::Device> toSchemaDevice (tracktion::Plugin& plugin);

/** The devices (reported plugins) of a plugin list (a track's or the master's) in chain order. */
[[nodiscard]] std::vector<tracktion::Plugin*> devicePlugins (tracktion::PluginList& plugins);
[[nodiscard]] std::vector<tracktion::Plugin*> devicePlugins (tracktion::Track& track);

/** The reported devices of a plugin list (a track's or the master's) in chain order. */
[[nodiscard]] std::vector<schema::Device> deviceList (tracktion::PluginList& plugins);
[[nodiscard]] std::vector<schema::Device> deviceList (tracktion::Track& track);

/** True if the plugin is a device that is an instrument (built-in instrument or VST3 instrument). */
[[nodiscard]] bool isInstrumentDevice (tracktion::Plugin& plugin);

/** The track's instrument (its first device that is an instrument), or nullptr. Only devices count: a synth
    plugin that is not a device (e.g. Tracktion's 4OSC in a foreign Edit) is not found, so device.addInstrument
    adds an instrument in front of it instead of replacing it. */
[[nodiscard]] tracktion::Plugin* findInstrument (tracktion::Track& track);

/** A device found by id: its chain (plugin list), track, plugin and index in the chain. */
struct DeviceLocation
{
    tracktion::Track* track = nullptr; ///< nullptr for a master device
    tracktion::Plugin* plugin = nullptr;
    int index = 0;
    tracktion::PluginList* chain = nullptr; ///< the track's plugin list or the master plugin list
    std::string trackId;                    ///< the track's or layer's id, or "master" (masterId) for a master device
};

/** The device with this id on one of the Edit's tracks (groups included), in a layer or on the master, or nullopt. */
[[nodiscard]] std::optional<DeviceLocation> findDevice (tracktion::Edit& edit, std::string_view deviceId);

/** Creates (but does not insert) a built-in device. Throws std::runtime_error if Tracktion cannot create it. */
[[nodiscard]] tracktion::Plugin::Ptr createBuiltinDevice (tracktion::Edit& edit, const BuiltinDeviceType& type);

/** Creates (but does not insert) a VST3 device and loads the plugin synchronously. Throws std::runtime_error with
    Tracktion's load error if the plugin cannot be created or loaded. */
[[nodiscard]] tracktion::Plugin::Ptr createVst3Device (tracktion::Edit& edit,
                                                       const juce::PluginDescription& description);

/** For a hosted plugin (tracktion::ExternalPlugin): stores its current bus layout in its state (IDs::layout)
    without an undo action, exactly as Tracktion's own flush would write it; other plugins are left alone. A later
    flush then records no layout change, so undoing that flush never applies an old layout to the live plugin
    (which Tracktion would do from its IDs::layout listener). Message thread only. */
void storeBusLayoutOutsideUndo (tracktion::Plugin& plugin);

/** For a hosted plugin: stores its bus layout (storeBusLayoutOutsideUndo), current program, state chunk and command
    values (writeCommandValues) in its state without undo actions, so the tree holds the plugin's state as it is now.
   Plugin state changes outside commands (the plugin's own UI, preparing for playback), so it is persisted without undo
   actions. Other plugins are left alone. Message thread only. */
void storePluginStateOutsideUndo (tracktion::Plugin& plugin);

/** Writes the command values of the plugin's parameters into `target` (its PLUGIN ValueTree or a copy of it) where they
    may differ from the values in the rest of its state, in the format of Tracktion's
    AutomatableEditItem::saveChangedParametersToState(), which restores them when the plugin is created. Unlike
    Tracktion this always includes the automated parameters of a hosted plugin (T-211): its state chunk can still hold
    a value played before, even if the value played now is the command value. Message thread only. */
void writeCommandValues (tracktion::Plugin& plugin, juce::ValueTree target, juce::UndoManager* undoManager);

/** For a hosted plugin: writes its current bus layout, program, state chunk and command values (writeCommandValues)
    into `target` (a PLUGIN ValueTree, e.g. the plugin's node in a copy of the Edit's state) without undo actions, as
    storePluginStateOutsideUndo writes them into the plugin's own state. Other plugins are left alone (their state lives
   in their tree). Message thread only. */
void writeCurrentPluginState (tracktion::Plugin& plugin, juce::ValueTree target);

/** Inserts `plugin` into a device chain (a track's or the master's plugin list) so that it becomes device
    `deviceIndex` (0..device count; the count = after the last device, before the track's sends and fader,
    Sends.h). Throws std::runtime_error if Tracktion refuses it. */
void insertDevice (tracktion::PluginList& plugins, const tracktion::Plugin::Ptr& plugin, int deviceIndex);
void insertDevice (tracktion::Track& track, const tracktion::Plugin::Ptr& plugin, int deviceIndex);

/** Removes the device from its track. Its current state is stored first (storePluginStateOutsideUndo), so undoing
    the removal restores it as it was when it was removed. With an instrument go its layers and separate outputs. */
void removeDevice (tracktion::Plugin& plugin);

/** Moves the device within its chain so that it ends up at `deviceIndex` (0..device count - 1). */
void moveDevice (tracktion::PluginList& plugins, tracktion::Plugin& plugin, int deviceIndex);
void moveDevice (tracktion::Track& track, tracktion::Plugin& plugin, int deviceIndex);

/** A bypassed device is a disabled Tracktion plugin (not processed; an effect passes audio through). */
[[nodiscard]] bool isDeviceBypassed (tracktion::Plugin& plugin);
void setDeviceBypassed (tracktion::Plugin& plugin, bool bypassed);
} // namespace vibe::model
