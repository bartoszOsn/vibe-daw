#include "vibe/app/UiResources.h"

#include <array>
#include <utility>

namespace vibe::app
{
std::optional<juce::File> resolveUiResourcePath (const juce::File& uiRoot, const juce::String& requestPath)
{
    try
    {
        if (uiRoot == juce::File() || !uiRoot.isDirectory())
            return std::nullopt;

        auto path = requestPath.upToFirstOccurrenceOf ("?", false, false).upToFirstOccurrenceOf ("#", false, false);
        // An escaped NUL would silently truncate the decoded juce::String ("a.js%00.png" -> "a.js").
        if (path.containsIgnoreCase ("%00"))
            return std::nullopt;
        path = juce::URL::removeEscapeChars (path);

        if (path.containsChar ('\\') || path.containsChar (':') || path.contains ("//"))
            return std::nullopt;

        path = path.trimCharactersAtStart ("/");
        if (path.isEmpty())
            path = "index.html";

        const auto segments = juce::StringArray::fromTokens (path, "/", "");
        for (const auto& segment : segments)
            if (segment.isEmpty() || segment == "." || segment == "..")
                return std::nullopt;

        const auto file = uiRoot.getChildFile (path);
        if (!file.isAChildOf (uiRoot) || !file.existsAsFile())
            return std::nullopt;

        return file;
    }
    catch (...)
    {
        return std::nullopt; // allocation failure
    }
}

juce::String uiMimeTypeFor (const juce::File& file)
{
    static constexpr std::array<std::pair<const char*, const char*>, 17> types{{
        {".html", "text/html; charset=utf-8"},
        {".js", "text/javascript; charset=utf-8"},
        {".mjs", "text/javascript; charset=utf-8"},
        {".css", "text/css; charset=utf-8"},
        {".json", "application/json"},
        {".map", "application/json"},
        {".svg", "image/svg+xml"},
        {".png", "image/png"},
        {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"},
        {".gif", "image/gif"},
        {".webp", "image/webp"},
        {".ico", "image/x-icon"},
        {".woff", "font/woff"},
        {".woff2", "font/woff2"},
        {".wasm", "application/wasm"},
        {".txt", "text/plain; charset=utf-8"},
    }};

    const auto extension = file.getFileExtension().toLowerCase();
    for (const auto& [ext, type] : types)
        if (extension == ext)
            return type;
    return "application/octet-stream";
}

std::optional<UiResource> loadUiResource (const juce::File& uiRoot, const juce::String& requestPath)
{
    const auto file = resolveUiResourcePath (uiRoot, requestPath);
    if (!file.has_value())
        return std::nullopt;

    try
    {
        juce::MemoryBlock block;
        if (!file->loadFileAsData (block))
            return std::nullopt;

        UiResource resource;
        const auto* bytes = static_cast<const std::byte*> (block.getData());
        resource.data.assign (bytes, bytes + block.getSize());
        resource.mimeType = uiMimeTypeFor (*file);
        return resource;
    }
    catch (...)
    {
        return std::nullopt; // allocation failure
    }
}

bool isUiDirectory (const juce::File& directory)
{
    return directory.getChildFile ("index.html").existsAsFile();
}

juce::File bundledUiDirectory (const juce::File& executable)
{
#if JUCE_MAC
    // <name>.app/Contents/MacOS/<name> -> <name>.app/Contents/Resources/ui
    return executable.getParentDirectory().getSiblingFile ("Resources").getChildFile ("ui");
#else
    return executable.getSiblingFile ("ui");
#endif
}

juce::String uiStartUrl (const juce::String& resourceRoot, int enginePort)
{
    const auto engineUrl = "ws://127.0.0.1:" + juce::String (enginePort);
    return resourceRoot + "index.html?engine=" + juce::URL::addEscapeChars (engineUrl, true);
}
} // namespace vibe::app
