#pragma once

#include "vibe/plugins/PluginScanner.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::plugins
{
/**
    The plugin catalogue (T-039): Vibe's built-in devices plus the VST3 plugins found by scans.

    Scanned plugins live in Tracktion's known-plugin list (tracktion::PluginManager::knownPluginList), which Tracktion
    loads from the engine settings (PropertyStorage, Settings.xml in the settings folder) when the engine starts; the
    catalogue writes it back and flushes the settings to disk after every scan, so a restarted engine lists the same
    plugins without scanning. Folders passed to a scan are remembered in the settings too (searchPaths()).

    VST3 ids: "vst3:" + the 8 lowercase hex digits of juce::PluginDescription::uniqueId (a hash of the VST3 class id),
    independent of where the plugin file is. Message thread only.
*/

/** Catalogue entry of a VST3 description (id, name, vendor, category, path). */
[[nodiscard]] schema::PluginInfo toPluginInfo (const juce::PluginDescription& description);

/** The catalogue as plugins.list reports it: built-in devices (model::builtinDeviceTypes() order), then scanned
    VST3 plugins sorted by name (case-insensitive), then id; the first entry wins if two files share an id. */
[[nodiscard]] std::vector<schema::PluginInfo> listPlugins (tracktion::Engine& engine);

/** A catalogue entry with what is needed to create it: the VST3 description (absent for built-in devices). */
struct CatalogueEntry
{
    schema::PluginInfo info;
    std::optional<juce::PluginDescription> vst3;
};

/** The plugins.list entry with this id (T-040), or nullopt. For a VST3 id that several scanned files share, the
    same entry as listPlugins() reports. */
[[nodiscard]] std::optional<CatalogueEntry> findPlugin (tracktion::Engine& engine, std::string_view id);

/** Folders remembered from earlier scans with explicit paths (engine settings), in the order first used. */
[[nodiscard]] std::vector<juce::File> searchPaths (tracktion::Engine& engine);

/** The system's standard VST3 folders (juce::VST3PluginFormat::getDefaultLocationsToSearch()). */
[[nodiscard]] std::vector<juce::File> defaultVst3Folders();

/**
    Scans `roots` (existing folders, searched recursively, or single plugin files) for VST3 plugins, each file in a
    child process (scanFileInChildProcess), and updates the catalogue: every VST3 entry whose file lies in one of the
    roots is replaced by what this scan found, and every VST3 entry under one of `vanishedRoots` (remembered folders
    that no longer exist) is removed. Result: the roots (scannedPaths), the plugins found (sorted by name, unique
    ids), the files that failed, and whether every file was scanned.

    The scan stops starting files when options.deadlineMilliseconds has passed, and a file never gets more than the
    time left. Files not scanned for that reason are listed in `remaining` (complete = false; their catalogue
    entries are kept); scanning them later (as roots) continues the scan. If `rememberRoots`, the roots that are
    not inside a standard or remembered folder are added to searchPaths(). Writes the known-plugin list and the
    search paths to the engine settings and flushes them to disk.
*/
[[nodiscard]] schema::PluginsScanResult scan (tracktion::Engine& engine, const std::vector<juce::File>& roots,
                                              bool rememberRoots, const ScannerOptions& options,
                                              const std::vector<juce::File>& vanishedRoots = {});
} // namespace vibe::plugins
