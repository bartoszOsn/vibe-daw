#pragma once

#include <juce_core/juce_core.h>

#include <cstddef>
#include <optional>
#include <vector>

namespace vibe::app
{
/** A file of the built UI, as returned to the WebView (mirrors juce::WebBrowserComponent::Resource). */
struct UiResource
{
    std::vector<std::byte> data;
    juce::String mimeType;
};

/**
    Maps a WebView resource request path (e.g. "/", "/assets/index-abc.js?v=1") to a file inside `uiRoot`.
    "/" (or empty) is index.html; query and fragment are ignored; percent-escapes are decoded. Returns nullopt
    for anything that is not an existing regular file strictly inside `uiRoot`: ".." segments, backslashes,
    NUL bytes, absolute or drive paths, and missing files.
*/
[[nodiscard]] std::optional<juce::File> resolveUiResourcePath (const juce::File& uiRoot,
                                                               const juce::String& requestPath);

/** MIME type for a UI file, by extension (application/octet-stream if unknown). */
[[nodiscard]] juce::String uiMimeTypeFor (const juce::File& file);

/** resolveUiResourcePath() + read the file. */
[[nodiscard]] std::optional<UiResource> loadUiResource (const juce::File& uiRoot, const juce::String& requestPath);

/** True if `directory` looks like a built UI (contains index.html). */
[[nodiscard]] bool isUiDirectory (const juce::File& directory);

/**
    Folder of the built UI bundled with the app: `<app>.app/Contents/Resources/ui` on macOS, `ui` next to the
    executable on Windows and Linux. `executable` is the running executable file.
*/
[[nodiscard]] juce::File bundledUiDirectory (const juce::File& executable);

/** URL the WebView opens: `<resourceRoot>index.html?engine=<ws://127.0.0.1:port, percent-encoded>`. */
[[nodiscard]] juce::String uiStartUrl (const juce::String& resourceRoot, int enginePort);
} // namespace vibe::app
