#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <string>
#include <vector>

namespace vibe::app
{
/** Default time the desktop app's --smoke-test waits for the UI before it fails. */
inline constexpr int defaultSmokeTestTimeoutSeconds = 60;

/** What --smoke-test checks. */
enum class SmokeTestKind
{
    /** --smoke-test (or --smoke-test=ui): the UI loaded the project over the WebSocket bridge. */
    ui,
    /** --smoke-test=audio-output: as `ui`, then transport.get must report the opened audio output: a real device,
        or the null device (isNull) with a logged fallback reason (T-091). Then logs the device types audio.getDevices
        reports (T-117: Windows CI checks that "ASIO" is registered). */
    audioOutput,
    /** --smoke-test=bridge: as `ui`, then window.vibeNative (the desktop bridge, T-035) must exist in the WebView
        and answer a ping through a native function. */
    bridge,
    /** --smoke-test=plugin-editor --smoke-test-plugin PATH (T-044): as `ui`, then scan the VST3 plugin at PATH
        (VibeTestGain), add it to a new audio track and open, focus and close its editor window with
        device.openEditor / device.closeEditor; the window must really be on screen. Finally reopen it and remove
        the device, which must close the window. */
    pluginEditor,
    /** --smoke-test=mcp-info (T-100): as `ui`, then app.getMcpInfo must report an mcpServerPath of an existing file
        inside the app folder (the MCP server bundled with the app). */
    mcpInfo,
    /** --smoke-test=devtools (T-221): as `ui`, then the page and the WebView must match the channel. Staging: engine
        errors from before and after the page loaded are in its console, and (Windows) DevTools open. Production:
       DevTools are off, the UI cannot open them, and no engine error is in the console. */
    devTools,
};

/** Command line of the desktop app (app/). */
struct AppOptions
{
    /** --smoke-test[=ui|audio-output|bridge|plugin-editor|mcp-info|devtools]: load the UI, wait until it has received a
       project.get response over the WebSocket bridge, run the check of smokeTestKind, then exit 0; exit 1 on failure or
       after the timeout. */
    bool smokeTest = false;
    SmokeTestKind smokeTestKind = SmokeTestKind::ui;
    /** --smoke-test-timeout SECONDS (1..3600). */
    int smokeTestTimeoutSeconds = defaultSmokeTestTimeoutSeconds;
    /** --smoke-test-plugin PATH: absolute path of the .vst3 plugin --smoke-test=plugin-editor uses (required by it). */
    std::optional<juce::File> smokeTestPlugin;
    /** --port N (0..65535; 0 = any free port). Absent: the default RPC port, or a free port with --smoke-test. */
    std::optional<int> port;
    /** --ui-dir PATH: folder with the built UI (index.html). Absent: the copy bundled with the app. */
    std::optional<juce::File> uiDirectory;
    bool showHelp = false;
    bool showVersion = false;
};

struct AppOptionsParseResult
{
    /** Empty if the command line is invalid (see error). */
    std::optional<AppOptions> options;
    std::string error;
    /** Arguments that were ignored (unknown options, e.g. ones added by the OS or a debugger). */
    std::vector<std::string> ignored;
};

/** Parses the arguments (without the executable name). Never throws. */
[[nodiscard]] AppOptionsParseResult parseAppOptions (const juce::StringArray& arguments);

/** Usage text for --help. */
[[nodiscard]] std::string appUsage();
} // namespace vibe::app
