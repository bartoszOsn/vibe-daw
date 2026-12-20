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
        or the null device (isNull) with a logged fallback reason (T-091). */
    audioOutput,
    /** --smoke-test=bridge: as `ui`, then window.vibeNative (the desktop bridge, T-035) must exist in the WebView
        and answer a ping through a native function. */
    bridge,
};

/** Command line of the desktop app (app/). */
struct AppOptions
{
    /** --smoke-test[=ui|audio-output|bridge]: load the UI, wait until it has received a project.get response over the
        WebSocket bridge, run the check of smokeTestKind, then exit 0; exit 1 on failure or after the timeout. */
    bool smokeTest = false;
    SmokeTestKind smokeTestKind = SmokeTestKind::ui;
    /** --smoke-test-timeout SECONDS (1..3600). */
    int smokeTestTimeoutSeconds = defaultSmokeTestTimeoutSeconds;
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
