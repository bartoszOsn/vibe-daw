#include "DevTools.h"

#include <juce_core/juce_core.h>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string_view>

// Defined by Vibe's patched copy of juce_WebBrowserComponent_windows.cpp (cmake/WebViewDevTools.cmake); linking fails
// if the unpatched file is compiled in, and in production there is no function that opens DevTools.
extern "C" int vibeWebViewDevToolsSetting();
extern "C" int vibeWebViewBrowserFunctions();
#if VIBE_CHANNEL_STAGING
extern "C" int vibeOpenWebViewDevTools();
#endif
#endif

namespace vibe::app
{
bool canOpenDevTools()
{
#if JUCE_WINDOWS && VIBE_CHANNEL_STAGING
    return true;
#else
    return false;
#endif
}

bool openDevTools()
{
#if JUCE_WINDOWS && VIBE_CHANNEL_STAGING
    return vibeOpenWebViewDevTools() != 0;
#else
    return false;
#endif
}

std::optional<bool> devToolsSetting()
{
#if JUCE_WINDOWS
    if (const auto setting = vibeWebViewDevToolsSetting(); setting >= 0)
        return setting != 0;
#endif
    return std::nullopt;
}

std::optional<std::string> browserFunctionsProblem()
{
#if JUCE_WINDOWS
    if (const auto setting = vibeWebViewBrowserFunctions(); setting != 0)
        return setting < 0 ? "the WebView does not tell whether the browser's menu and shortcuts are off"
                           : "the browser's menu, shortcuts or zoom are on in the WebView's settings";
#endif
    return std::nullopt;
}

#if JUCE_WINDOWS
namespace
{
BOOL CALLBACK findDevToolsWindow (HWND window, LPARAM found)
{
    wchar_t title[256] = {};
    const auto length = GetWindowTextW (window, title, 256);
    if (length <= 0 || !IsWindowVisible (window) ||
        std::wstring_view (title, static_cast<std::size_t> (length)).find (L"DevTools") == std::wstring_view::npos)
        return TRUE;
    *reinterpret_cast<bool*> (found) = true;
    return FALSE;
}
} // namespace
#endif

bool devToolsWindowShown()
{
    bool found = false;
#if JUCE_WINDOWS
    EnumWindows (findDevToolsWindow, reinterpret_cast<LPARAM> (&found));
#endif
    return found;
}
} // namespace vibe::app
