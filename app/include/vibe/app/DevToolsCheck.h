#pragma once

#include "vibe/app/AppChannel.h"

#include <juce_core/juce_core.h>

#include <optional>
#include <string>

namespace vibe::app
{
/** Parts of the desktop app's --smoke-test=devtools (T-221). The smoke test logs an engine error before the page loads
    and another one later, then looks at what the page has. */

/** User script that runs before all others and records what goes to the page's console. */
[[nodiscard]] juce::String devToolsProbeSetupScript();

/** Script that evaluates to the state of the page as JSON text. */
[[nodiscard]] juce::String devToolsProbeScript();

/** What devToolsProbeScript() reported. */
struct DevToolsProbe
{
    /** window.vibeNative.openDevTools exists, so the menu has its entry. */
    bool canOpen = false;
    /** The version and the channel the UI shows. */
    juce::String version;
    juce::String channel;
    /** The console lines that come from the engine, each with the level in front ("error [engine] ..."). */
    juce::StringArray engineLines;
};
[[nodiscard]] std::optional<DevToolsProbe> parseDevToolsProbe (const juce::var& evaluationResult);

/** Why the page of an app of this channel is not as it should be, or nothing. `canOpen`: this system can open DevTools
    in a staging app. `webViewSetting`: whether the WebView itself allows DevTools, if known. */
[[nodiscard]] std::optional<std::string> devToolsProblem (const DevToolsProbe& probe, Channel channel, bool canOpen,
                                                          std::optional<bool> webViewSetting);
} // namespace vibe::app
