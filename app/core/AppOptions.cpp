#include "vibe/app/AppOptions.h"

#include "vibe/rpc/RpcServer.h"

#include <charconv>
#include <string_view>

namespace vibe::app
{
namespace
{
std::optional<int> parseInt (const juce::String& text, int minimum, int maximum)
{
    const auto utf8 = text.toStdString();
    int value = 0;
    const auto* end = utf8.data() + utf8.size();
    const auto [ptr, ec] = std::from_chars (utf8.data(), end, value);
    if (utf8.empty() || ec != std::errc() || ptr != end || value < minimum || value > maximum)
        return std::nullopt;
    return value;
}
} // namespace

AppOptionsParseResult parseAppOptions (const juce::StringArray& arguments)
{
    AppOptionsParseResult result;

    try
    {
        AppOptions options;

        for (int i = 0; i < arguments.size(); ++i)
        {
            const auto& arg = arguments[i];
            const auto hasValue = i + 1 < arguments.size();

            if (arg == "--smoke-test" || arg == "--smoke-test=ui")
            {
                options.smokeTest = true;
                options.smokeTestKind = SmokeTestKind::ui;
            }
            else if (arg == "--smoke-test=audio-output")
            {
                options.smokeTest = true;
                options.smokeTestKind = SmokeTestKind::audioOutput;
            }
            else if (arg == "--smoke-test=bridge")
            {
                options.smokeTest = true;
                options.smokeTestKind = SmokeTestKind::bridge;
            }
            else if (arg == "--smoke-test=plugin-editor")
            {
                options.smokeTest = true;
                options.smokeTestKind = SmokeTestKind::pluginEditor;
            }
            else if (arg == "--smoke-test=mcp-info")
            {
                options.smokeTest = true;
                options.smokeTestKind = SmokeTestKind::mcpInfo;
            }
            else if (arg == "--smoke-test=devtools")
            {
                options.smokeTest = true;
                options.smokeTestKind = SmokeTestKind::devTools;
            }
            else if (arg.startsWith ("--smoke-test="))
            {
                result.error = "unknown smoke test '" + arg.fromFirstOccurrenceOf ("=", false, false).toStdString() +
                               "' (expected ui, audio-output, bridge, plugin-editor, mcp-info or devtools)";
                return result;
            }
            else if (arg == "--smoke-test-plugin")
            {
                if (!hasValue || !juce::File::isAbsolutePath (arguments[i + 1]))
                {
                    result.error = "--smoke-test-plugin needs an absolute path";
                    return result;
                }
                options.smokeTestPlugin = juce::File (arguments[i + 1]);
                ++i;
            }
            else if (arg == "--smoke-test-timeout")
            {
                const auto seconds = hasValue ? parseInt (arguments[i + 1], 1, 3600) : std::nullopt;
                if (!seconds.has_value())
                {
                    result.error = "--smoke-test-timeout needs a number of seconds between 1 and 3600";
                    return result;
                }
                options.smokeTestTimeoutSeconds = *seconds;
                ++i;
            }
            else if (arg == "--port")
            {
                const auto port = hasValue ? parseInt (arguments[i + 1], 0, 65535) : std::nullopt;
                if (!port.has_value())
                {
                    result.error = "--port needs a number between 0 and 65535";
                    return result;
                }
                options.port = *port;
                ++i;
            }
            else if (arg == "--ui-dir")
            {
                if (!hasValue || !juce::File::isAbsolutePath (arguments[i + 1]))
                {
                    result.error = "--ui-dir needs an absolute path";
                    return result;
                }
                options.uiDirectory = juce::File (arguments[i + 1]);
                ++i;
            }
            else if (arg == "--help" || arg == "-h")
            {
                options.showHelp = true;
            }
            else if (arg == "--version" || arg == "-v")
            {
                options.showVersion = true;
            }
            else
            {
                // E.g. macOS "-psn_0_12345" from Finder or "-NSDocumentRevisionsDebugMode YES" from Xcode.
                result.ignored.push_back (arg.toStdString());
            }
        }

        if (options.smokeTest && options.smokeTestKind == SmokeTestKind::pluginEditor &&
            !options.smokeTestPlugin.has_value())
        {
            result.error = "--smoke-test=plugin-editor needs --smoke-test-plugin PATH (the VibeTestGain .vst3)";
            return result;
        }

        result.options = options;
    }
    catch (...)
    {
        result.options.reset();
        result.error = "out of memory while parsing the command line";
    }

    return result;
}

std::string appUsage()
{
    return "Usage: VibeDAW [--port N] [--ui-dir PATH]\n"
           "              [--smoke-test[=ui|audio-output|bridge|plugin-editor|mcp-info|devtools]\n"
           "               [--smoke-test-timeout S] [--smoke-test-plugin PATH]] [--version] [--help]\n"
           "  --port N      engine RPC port (default " +
           std::to_string (rpc::defaultRpcPort) +
           ", a free port if it is taken; 0 = any free port)\n"
           "  --ui-dir PATH load the UI from this folder (absolute; default: the UI bundled with the app)\n"
           "  --smoke-test  open the UI, wait until it has loaded the project from the engine over the\n"
           "                WebSocket bridge and has set the window title, then exit 0 (exit 1 on timeout or error;\n"
           "                default port: any free port)\n"
           "  --smoke-test=audio-output  as --smoke-test, then log the audio output reported by transport.get\n"
           "                (\"VibeDAW: audio output {...}\") and exit 0 if it is a real device or the null device\n"
           "                after a logged fallback; also logs the device types audio.getDevices reports\n"
           "                (\"VibeDAW: smoke test: audio device types [...]\")\n"
           "  --smoke-test=bridge  as --smoke-test, then check that window.vibeNative exists in the WebView and\n"
           "                answers vibeNative.ping (\"VibeDAW: smoke test: vibeNative.ping answered {...}\")\n"
           "  --smoke-test=plugin-editor --smoke-test-plugin PATH  as --smoke-test, then scan the VST3 plugin at\n"
           "                PATH (absolute; VibeTestGain), add it to a new track, open its editor window with\n"
           "                device.openEditor, bring it to the front, close it with device.closeEditor, reopen it\n"
           "                and remove the device (which must close the window)\n"
           "  --smoke-test=mcp-info  as --smoke-test, then check that app.getMcpInfo reports the MCP server\n"
           "                bundled with the app (mcpServerPath: an existing file inside the app folder)\n"
           "  --smoke-test=devtools  as --smoke-test, then check that a staging app has engine errors in the page's\n"
           "                console and (Windows) opens DevTools, and that a production app does neither\n"
           "  --smoke-test-timeout S  seconds before --smoke-test fails (default " +
           std::to_string (defaultSmokeTestTimeoutSeconds) +
           ")\n"
           "  --version     print version information\n";
}
} // namespace vibe::app
