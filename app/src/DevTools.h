#pragma once

#include <optional>
#include <string>

namespace vibe::app
{
/** DevTools of the WebView (T-221). Only WebView2 has a call that opens them, and only the staging app contains it (see
    the JUCE patch in cmake/Dependencies.cmake). All on the message thread. */

/** This app can open DevTools: a staging app on Windows. */
[[nodiscard]] bool canOpenDevTools();

/** Opens the DevTools window. False if that is not possible (now). */
bool openDevTools();

/** Whether the WebView's own setting allows DevTools (shortcuts, context menu); nothing where it cannot be read. */
[[nodiscard]] std::optional<bool> devToolsSetting();

/** What is wrong if the browser's own context menu, shortcuts or zoom are not off in the WebView (T-157), or nothing;
    also nothing where there is no such setting (macOS, Linux). */
[[nodiscard]] std::optional<std::string> browserFunctionsProblem();

/** Whether a DevTools window is on screen (--smoke-test=devtools). */
[[nodiscard]] bool devToolsWindowShown();
} // namespace vibe::app
