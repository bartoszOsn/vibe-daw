#include "vibe/app/WebViewJson.h"

namespace vibe::app
{
juce::String toAsciiJson (const juce::var& value)
{
    return juce::JSON::toString (
        value,
        juce::JSON::FormatOptions{}.withSpacing (juce::JSON::Spacing::none).withEncoding (juce::JSON::Encoding::ascii));
}

juce::var encodeForWebView (const juce::var& value)
{
    return juce::var (toAsciiJson (value));
}

juce::var decodeFromWebView (const juce::var& payload)
{
    if (!payload.isString())
        return payload;
    // Any JSON value (JSON::parse would only accept an object or an array); void if the text is not valid JSON.
    return juce::JSON::fromString (payload.toString());
}

std::optional<juce::String> windowTitleFromShellEvent (const juce::var& event)
{
    if (event.getProperty ("type", {}).toString() != "title")
        return std::nullopt;
    const auto title = event.getProperty ("title", {});
    if (!title.isString() || title.toString().isEmpty())
        return std::nullopt;
    return title.toString().substring (0, maxWindowTitleLength);
}
} // namespace vibe::app
