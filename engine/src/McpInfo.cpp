#include "vibe/McpInfo.h"

namespace vibe
{
namespace
{
bool isFilesystemRoot (const juce::File& folder)
{
    return folder.getParentDirectory() == folder;
}

/** `<folder>/mcp-server/dist/main.js` if it exists and folder is not a filesystem/drive root. */
std::optional<juce::File> entryIn (const juce::File& folder)
{
    if (isFilesystemRoot (folder))
        return std::nullopt;
    const auto entry = folder.getChildFile ("mcp-server").getChildFile ("dist").getChildFile ("main.js");
    if (!entry.existsAsFile())
        return std::nullopt;
    return entry;
}

/** True when folder is the root of a Vibe DAW source checkout (pnpm-workspace.yaml + package.json "vibe-daw"). */
bool isVibeRepoRoot (const juce::File& folder)
{
    if (!folder.getChildFile ("pnpm-workspace.yaml").existsAsFile())
        return false;
    const auto packageJson = folder.getChildFile ("package.json");
    if (!packageJson.existsAsFile())
        return false;
    const auto parsed = juce::JSON::parse (packageJson.loadFileAsString());
    return parsed.isObject() && parsed.getProperty ("name", {}).toString() == juce::String (vibeRepoPackageName);
}
} // namespace

McpServerLocation findMcpServerEntry (const McpServerLookup& lookup)
{
    const auto overridePath =
        lookup.overridePath.value_or (juce::SystemStats::getEnvironmentVariable (mcpServerPathVariable, {})).trim();

    if (overridePath.isNotEmpty())
    {
        if (!juce::File::isAbsolutePath (overridePath))
            return {std::nullopt,
                    std::string (mcpServerPathVariable) +
                        " must be the absolute path of mcp-server/dist/main.js, got: " + overridePath.toStdString()};
        const juce::File entry (overridePath);
        if (!entry.existsAsFile())
            return {std::nullopt, std::string (mcpServerPathVariable) +
                                      " names a file that does not exist: " + entry.getFullPathName().toStdString()};
        return {entry, {}};
    }

    const auto& start = lookup.startFolder;
    // 1. Bundled next to the executable.
    if (auto entry = entryIn (start))
        return {*entry, {}};

    // 2. Bundled in a macOS app: the executable is in <App>.app/Contents/MacOS, resources in Contents/Resources.
    const auto contents = start.getParentDirectory();
    if (start.getFileName() == "MacOS" && contents.getFileName() == "Contents")
        if (auto entry = entryIn (contents.getChildFile ("Resources")))
            return {*entry, {}};

    // 3. The nearest Vibe DAW source checkout above the executable (development build). Unmarked ancestors are
    //    ignored; the search ends at the first marked checkout even if its server is not built, so it never walks
    //    on to (possibly writable, planted) folders above the checkout.
    auto folder = start;
    for (int level = 1; level < mcpServerSearchDepth && !isFilesystemRoot (folder); ++level)
    {
        folder = folder.getParentDirectory();
        if (isVibeRepoRoot (folder))
        {
            if (auto entry = entryIn (folder))
                return {*entry, {}};
            break;
        }
    }

    return {std::nullopt, "The MCP server (mcp-server/dist/main.js) was not found in " +
                              lookup.startFolder.getFullPathName().toStdString() +
                              " (or a Vibe DAW source folder above it). Build it with \"pnpm --filter "
                              "@vibe-daw/mcp-server build\" in the Vibe DAW "
                              "source folder, or start Vibe DAW with the environment variable " +
                              mcpServerPathVariable + " set to the absolute path of main.js."};
}
} // namespace vibe
