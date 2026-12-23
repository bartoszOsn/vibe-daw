#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <string>

namespace vibe
{
/** Environment variable of the engine that names the MCP server entry script explicitly (T-099). */
inline constexpr const char* mcpServerPathVariable = "VIBE_MCP_SERVER";

/** Where the MCP server entry script (mcp-server/dist/main.js) was found, or why not. */
struct McpServerLocation
{
    /** Absolute path of the entry script; empty when not found. */
    std::optional<juce::File> entry;
    /** Explanation and fix when `entry` is empty; empty otherwise. */
    std::string hint;
};

/** How app.getMcpInfo looks for the MCP server entry (T-099). Tests replace both fields. */
struct McpServerLookup
{
    /** The executable's folder. The bundled server lives in `<folder>/mcp-server/dist/main.js` (or, in a macOS app
        bundle, `Contents/Resources/mcp-server/dist/main.js`); parent folders are searched only for a Vibe DAW
        source checkout (development build, e.g. build/linux-debug/bin), see findMcpServerEntry. */
    juce::File startFolder = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getParentDirectory();

    /** Explicit entry path; when unset, the engine's VIBE_MCP_SERVER environment variable is read at lookup time. */
    std::optional<juce::String> overridePath;
};

/** "name" in the root package.json of the Vibe DAW repository; marks a source checkout (T-099). */
inline constexpr const char* vibeRepoPackageName = "vibe-daw";

/** Number of folders searched: startFolder and up to this many minus one of its parents. */
inline constexpr int mcpServerSearchDepth = 10;

/**
    Finds the MCP server entry script.

    - A non-empty override (lookup.overridePath, else VIBE_MCP_SERVER) wins: it must be an absolute path of an
      existing file, otherwise nothing is found and the hint says what is wrong (no fallback to the search, so a
      typo is not hidden by another copy of the server).
    - Otherwise, in this order, the first existing file wins:
      1. `<startFolder>/mcp-server/dist/main.js` (server bundled next to the executable);
      2. `<startFolder>/../Resources/mcp-server/dist/main.js` when startFolder is `<App>.app/Contents/MacOS`
         (server bundled in a macOS app);
      3. `<parent>/mcp-server/dist/main.js` for the parents of startFolder (mcpServerSearchDepth folders in total,
         counting startFolder), but only in a parent that is a Vibe DAW source checkout: it holds
         `pnpm-workspace.yaml` and a `package.json` whose "name" is vibeRepoPackageName. The search stops at the
         first (nearest) such checkout, also when its server is not built (T-100).
      A filesystem or drive root is never accepted (anyone may create folders in `C:\` or `/tmp`, so an unmarked
      ancestor could hold a planted script that the user's AI client would then run).
*/
[[nodiscard]] McpServerLocation findMcpServerEntry (const McpServerLookup& lookup);
} // namespace vibe
