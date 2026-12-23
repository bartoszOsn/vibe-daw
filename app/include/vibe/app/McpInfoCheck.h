#pragma once

#include <juce_core/juce_core.h>
#include <nlohmann/json.hpp>

#include <string>

namespace vibe::app
{
/** Outcome of the desktop app's --smoke-test=mcp-info check (T-100). */
struct McpInfoCheck
{
    bool passed = false;
    /** One line for the log: where the MCP server was found, or why the check failed. */
    std::string message;
};

/** The folder that holds everything the app ships: the `<name>.app` bundle on macOS (executable in
    `<name>.app/Contents/MacOS`), otherwise the executable's folder. */
[[nodiscard]] juce::File appRootFolder (const juce::File& executable);

/** Checks an app.getMcpInfo result: passes when `mcpServerPath` is set, names an existing file and lies inside
    appRoot (the MCP server bundled with the app, not a source checkout or a VIBE_MCP_SERVER override elsewhere). */
[[nodiscard]] McpInfoCheck checkBundledMcpServer (const nlohmann::json& mcpInfo, const juce::File& appRoot);
} // namespace vibe::app
