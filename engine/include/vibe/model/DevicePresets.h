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
    Device presets (T-042): what device.listPresets reports and device.loadPreset loads.

    | kind      | source                                                                 | id                      |
    |-----------|------------------------------------------------------------------------|-------------------------|
    | "program" | the hosted plugin's factory programs (AudioPluginInstance programs),   | "program:<index>"       |
    |           | or a built-in device's factory presets (BuiltinPresets.h, T-128)       |                         |
    | "file"    | .vstpreset files in <root>/<vendor>/<plugin name>/ (recursive) under   | "file:<absolute path>"  |
    |           | the VST3 preset roots (standardVst3PresetRoots(), or a test override)  |                         |
    A preset file counts only if its header carries the plugin's own VST3 class id (read from the preset JUCE's
    host writes for the live plugin), so files of other plugins in the same folder are left out. Built-in devices
    have no preset files; VST3 devices without a loaded plugin have no presets.

    A built-in preset sets every parameter of the device as device.setParameter does (undo and persistence too).

    Undo and persistence of VST3 presets (ADR-063): loading a preset changes the live plugin only; the plugin's chunk
    reaches the tree at the next save flush. loadDevicePreset records a PresetLoadAction holding the plugin's whole
    state (program number + state chunk, as Tracktion's flush/restore use them) from before and after the load; undo
    and redo apply them to the live plugin, which is looked up by device id each time (so it also works after
    undoing a removal). No tree change is recorded.
    Automated parameters (T-211): the preset sets their command values, as built-in presets do, and undo restores the
    old ones; the automation goes on playing its values.

    Message thread only.
*/

/** The standard VST3 preset roots of this platform (Steinberg's "Preset Locations"), whether they exist or not:
    Windows: <Documents>/VST3 Presets, %APPDATA%/VST3 Presets, %PROGRAMDATA%/VST3 Presets;
    macOS: ~/Library/Audio/Presets, /Library/Audio/Presets, /Network/Library/Audio/Presets;
    Linux: ~/.vst3/presets, /usr/share/vst3/presets, /usr/local/share/vst3/presets. */
[[nodiscard]] std::vector<juce::File> standardVst3PresetRoots();

/** The device's presets: factory programs in the plugin's order, then matching preset files sorted by path. */
[[nodiscard]] std::vector<schema::DevicePreset> devicePresets (tracktion::Plugin& plugin,
                                                               const std::vector<juce::File>& presetRoots);

/** Only the factory programs or built-in presets (no file system access). */
[[nodiscard]] std::vector<schema::DevicePreset> deviceProgramPresets (tracktion::Plugin& plugin);

/** Only the preset files, sorted by path. Symlinks are followed but never around a loop, and a file reached under
    several paths is listed once (under the first path in sort order). */
[[nodiscard]] std::vector<schema::DevicePreset> devicePresetFiles (tracktion::Plugin& plugin,
                                                                   const std::vector<juce::File>& presetRoots);

/** Whether the (absolute) file lies inside one of the device's preset folders, <root>/<vendor>/<plugin name>/,
    whether it exists or not. False for devices without presets. */
[[nodiscard]] bool isInDevicePresetFolders (tracktion::Plugin& plugin, const std::vector<juce::File>& presetRoots,
                                            const juce::File& file);

/** Loads a preset (one of devicePresets()) into the device and records the undo action (see above). Returns false
    if the plugin refused it (e.g. the file changed and is no longer valid). */
[[nodiscard]] bool loadDevicePreset (tracktion::Plugin& plugin, const schema::DevicePreset& preset);

namespace detail
{
/** The 32-character VST3 class id in the header of .vstpreset data, or nullopt if the data is no .vstpreset. */
[[nodiscard]] std::optional<std::string> vstPresetClassId (const void* data, size_t size);
} // namespace detail
} // namespace vibe::model
