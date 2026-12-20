#pragma once

#include <juce_core/juce_core.h>

#include <optional>

namespace vibe::app
{
/** T-096: payloads that cross the WebView bridge (the `vibeShell` events, the `window.vibeNative` native function
    arguments and results, the `vibeNativeDrop` event) travel as a JSON *string* whose text is pure ASCII: every
    character outside ASCII is written as a \uXXXX escape (UTF-16 surrogate pairs above U+FFFF).

    Why: on Linux, JUCE's WebKitGTK backend passes every message between the app and its WebKit helper process as
    JSON and builds a juce::String from the raw UTF-8 bytes (juce_WebBrowserComponent_linux.cpp), which asserts on
    any non-ASCII byte (juce_String.cpp) and may mangle the text. An ASCII-only payload never reaches that path
    with non-ASCII bytes, on every platform. The page side of the format is ui/src/shell/asciiJson.ts (UI) and
    app/bridge/vibeNativeBridge.js (bridge script); both escape the same way. */

/** `value` as compact JSON text containing only ASCII characters. */
[[nodiscard]] juce::String toAsciiJson (const juce::var& value);

/** What the app passes to the WebView (native function results, events): `value` as an ASCII JSON string. */
[[nodiscard]] juce::var encodeForWebView (const juce::var& value);

/** What the app received from the WebView: a string payload is parsed as JSON (\uXXXX escapes decoded, surrogate
    pairs joined); invalid JSON gives a void var. Any other payload is returned unchanged. */
[[nodiscard]] juce::var decodeFromWebView (const juce::var& payload);

/** Longest window title the app accepts from the UI (ADR-055), in characters. */
inline constexpr int maxWindowTitleLength = 256;

/** The window title of a decoded `vibeShell` event { type: "title", title } (T-034), cut to maxWindowTitleLength
    characters; nothing for other events or an empty title. */
[[nodiscard]] std::optional<juce::String> windowTitleFromShellEvent (const juce::var& event);
} // namespace vibe::app
