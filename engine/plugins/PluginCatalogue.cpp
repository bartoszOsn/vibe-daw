#include "vibe/plugins/PluginCatalogue.h"

#include "vibe/model/Devices.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace vibe::plugins
{
namespace
{
/** Settings key of the folders remembered from scans with explicit paths (an XML list of <PATH value="..."/>). */
constexpr const char* searchPathsKey = "vibePluginSearchPaths";

/** Tracktion's settings key for the known-plugin list (tracktion_PluginManager.cpp getPluginListPropertyName()):
    Tracktion loads the list from it when the engine starts. */
constexpr tracktion::SettingID knownPluginListSetting =
#if JUCE_64BIT
    tracktion::SettingID::knownPluginList64;
#else
    tracktion::SettingID::knownPluginList;
#endif

const juce::String vst3FormatName = "VST3";

std::string toStd (const juce::String& text)
{
    return text.toStdString();
}

bool isVst3 (const juce::PluginDescription& description)
{
    return description.pluginFormatName == vst3FormatName;
}

/** Name order, case-insensitive, then id, then path, so the order never depends on the scan order. */
bool byName (const schema::PluginInfo& a, const schema::PluginInfo& b)
{
    const auto nameOrder = juce::String (a.name).compareIgnoreCase (juce::String (b.name));
    if (nameOrder != 0)
        return nameOrder < 0;
    if (a.id != b.id)
        return a.id < b.id;
    return a.path < b.path;
}

/** Sorts by name and keeps the first entry of each id. */
void sortUnique (std::vector<schema::PluginInfo>& plugins)
{
    std::stable_sort (plugins.begin(), plugins.end(), byName);
    std::set<std::string> seen;
    plugins.erase (std::remove_if (plugins.begin(), plugins.end(),
                                   [&seen] (const schema::PluginInfo& info) { return !seen.insert (info.id).second; }),
                   plugins.end());
}

bool isInside (const juce::File& file, const juce::File& root)
{
    return file == root || file.isAChildOf (root);
}

/** The plugin files to scan under `root`: the root itself if it is a plugin file, otherwise every plugin file in
    the folder and its subfolders (plugin bundles are not searched inside). Sorted, so the scan order is stable. */
juce::StringArray pluginFilesIn (juce::AudioPluginFormat& format, const juce::File& root)
{
    juce::StringArray files;
    if (format.fileMightContainThisPluginType (root.getFullPathName()))
    {
        files.add (root.getFullPathName());
        return files;
    }
    if (root.isDirectory())
    {
        juce::FileSearchPath searchPath;
        searchPath.add (root);
        files = format.searchPathsForPlugins (searchPath, true, false);
    }
    files.sortNatural();
    return files;
}

void saveSearchPaths (tracktion::Engine& engine, const std::vector<juce::File>& paths)
{
    juce::XmlElement xml ("PLUGIN_SEARCH_PATHS");
    for (const auto& path : paths)
        xml.createNewChildElement ("PATH")->setAttribute ("value", path.getFullPathName());
    engine.getPropertyStorage().getPropertiesFile().setValue (searchPathsKey, &xml);
}

/** Writes the known-plugin list to the settings now (Tracktion would do it only asynchronously, on a change message)
    and flushes the settings file, so a crash or kill right after the scan keeps the result. */
void persist (tracktion::Engine& engine)
{
    auto& storage = engine.getPropertyStorage();
    if (const auto xml = engine.getPluginManager().knownPluginList.createXml())
        storage.setXmlProperty (knownPluginListSetting, *xml);
    storage.flushSettingsToDisk();
}
} // namespace

schema::PluginInfo toPluginInfo (const juce::PluginDescription& description)
{
    schema::PluginInfo info;
    info.id = model::vst3PluginId (description.uniqueId);
    info.name = toStd (description.name);
    info.vendor = toStd (description.manufacturerName);
    info.format = schema::PluginFormat::vst3;
    info.category = description.isInstrument ? schema::PluginCategory::instrument : schema::PluginCategory::effect;
    info.builtIn = false;
    info.path = toStd (description.fileOrIdentifier);
    return info;
}

std::vector<schema::PluginInfo> listPlugins (tracktion::Engine& engine)
{
    std::vector<schema::PluginInfo> builtins;
    for (const auto& type : model::builtinDeviceTypes())
    {
        if (!type.inCatalogue)
            continue;
        schema::PluginInfo info;
        info.id = std::string (type.pluginId);
        info.name = std::string (type.name);
        info.vendor = std::string (type.vendor);
        info.format = schema::PluginFormat::builtin;
        info.category = type.instrument ? schema::PluginCategory::instrument : schema::PluginCategory::effect;
        info.builtIn = true;
        builtins.push_back (std::move (info));
    }

    std::vector<schema::PluginInfo> scanned;
    for (const auto& description : engine.getPluginManager().knownPluginList.getTypes())
        if (isVst3 (description))
            scanned.push_back (toPluginInfo (description));
    sortUnique (scanned);

    builtins.insert (builtins.end(), scanned.begin(), scanned.end());
    return builtins;
}

std::optional<CatalogueEntry> findPlugin (tracktion::Engine& engine, std::string_view id)
{
    if (const auto* type = model::findBuiltinDevice (id))
    {
        for (auto& info : listPlugins (engine))
            if (info.id == type->pluginId)
                return CatalogueEntry{std::move (info), std::nullopt};
        return std::nullopt;
    }

    // The entry listPlugins() keeps for this id: the first in name order (sortUnique()).
    std::optional<CatalogueEntry> best;
    for (const auto& description : engine.getPluginManager().knownPluginList.getTypes())
    {
        if (!isVst3 (description))
            continue;
        auto info = toPluginInfo (description);
        if (info.id == id && (!best || byName (info, best->info)))
            best = CatalogueEntry{std::move (info), description};
    }
    return best;
}

std::vector<juce::File> searchPaths (tracktion::Engine& engine)
{
    std::vector<juce::File> paths;
    if (const auto xml = engine.getPropertyStorage().getPropertiesFile().getXmlValue (searchPathsKey))
        for (const auto* element : xml->getChildWithTagNameIterator ("PATH"))
            if (const auto value = element->getStringAttribute ("value"); juce::File::isAbsolutePath (value))
                paths.emplace_back (value);
    return paths;
}

std::vector<juce::File> defaultVst3Folders()
{
    std::vector<juce::File> folders;
#if JUCE_PLUGINHOST_VST3
    const auto locations = juce::VST3PluginFormat().getDefaultLocationsToSearch();
    for (int i = 0; i < locations.getNumPaths(); ++i)
        folders.push_back (locations[i]);
#endif
    return folders;
}

schema::PluginsScanResult scan (tracktion::Engine& engine, const std::vector<juce::File>& roots, bool rememberRoots,
                                const ScannerOptions& options, const std::vector<juce::File>& vanishedRoots)
{
    schema::PluginsScanResult result;
    result.complete = true;
    auto& knownPlugins = engine.getPluginManager().knownPluginList;

    std::vector<juce::PluginDescription> found;
    std::set<juce::String> remaining;
#if JUCE_PLUGINHOST_VST3
    juce::VST3PluginFormat format;
    juce::StringArray files;
    for (const auto& root : roots)
    {
        result.scannedPaths.push_back (toStd (root.getFullPathName()));
        files.addArray (pluginFilesIn (format, root));
    }
    files.removeDuplicates (false); // a file inside two of the roots is scanned once

    // The time budget of this call: a file starts only while there is time left, and gets at most the time left.
    // A file stopped because the budget ran out (not its own timeout) is not a failure: it stays for a later call.
    const auto start = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < files.size(); ++i)
    {
        const auto& file = files[i];
        const auto left =
            options.deadlineMilliseconds - static_cast<int> (juce::Time::getMillisecondCounterHiRes() - start);
        auto fileOptions = options;
        fileOptions.timeoutMilliseconds = std::min (options.timeoutMilliseconds, left);
        auto scanned = left > 0 ? scanFileInChildProcess (vst3FormatName, file, fileOptions) : FileScanResult{};
        if (left <= 0 || (scanned.timedOut && fileOptions.timeoutMilliseconds < options.timeoutMilliseconds))
        {
            for (int j = i; j < files.size(); ++j)
            {
                remaining.insert (files[j]);
                result.remaining.push_back (toStd (files[j]));
            }
            result.complete = false;
            break;
        }
        if (!scanned.ok())
        {
            result.failed.push_back (schema::PluginScanFailure{toStd (file), scanned.failure});
            continue;
        }
        for (auto& description : scanned.found)
            if (isVst3 (description))
                found.push_back (std::move (description));
    }
#endif

    // Replace every entry from the scanned roots (plugins that are gone or failed leave the catalogue), except the
    // entries of files not reached in time; drop the entries under roots that no longer exist.
    for (const auto& description : knownPlugins.getTypes())
    {
        if (!isVst3 (description))
            continue;
        const juce::File file (description.fileOrIdentifier);
        const auto inside = [&file] (const juce::File& root) { return isInside (file, root); };
        const bool replaced =
            std::any_of (roots.begin(), roots.end(), inside) && remaining.count (description.fileOrIdentifier) == 0;
        if (replaced || std::any_of (vanishedRoots.begin(), vanishedRoots.end(), inside))
            knownPlugins.removeType (description);
    }

    for (const auto& description : found)
    {
        knownPlugins.addType (description);
        result.plugins.push_back (toPluginInfo (description));
    }
    sortUnique (result.plugins);

    if (rememberRoots)
    {
        // A root inside a standard or remembered folder (e.g. a file from `remaining`) is covered already.
        auto remembered = searchPaths (engine);
        const auto standard = defaultVst3Folders();
        for (const auto& root : roots)
        {
            const auto covers = [&root] (const juce::File& folder) { return isInside (root, folder); };
            if (std::none_of (remembered.begin(), remembered.end(), covers) &&
                std::none_of (standard.begin(), standard.end(), covers))
                remembered.push_back (root);
        }
        saveSearchPaths (engine, remembered);
    }

    persist (engine);
    return result;
}
} // namespace vibe::plugins
