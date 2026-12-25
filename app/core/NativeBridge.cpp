#include "vibe/app/NativeBridge.h"

#include "vibe/app/NativeBridgeScript.h"
#include "vibe/app/WebViewJson.h"

namespace vibe::app
{
const char* nativeBridgeScript()
{
    return generated::vibeNativeBridgeScript;
}

juce::String appInfoScript (Channel channel, bool canOpenDevTools)
{
    juce::DynamicObject::Ptr info (new juce::DynamicObject());
    info->setProperty ("version", juce::String (displayVersion (channel)));
    info->setProperty ("channel", juce::String (channelName (channel)));
    info->setProperty ("devTools", channel == Channel::staging && canOpenDevTools);
    return "window.__vibeAppInfo = " + toAsciiJson (juce::var (info.get())) + ";";
}

juce::var makePingReply (const juce::String& nonce, const juce::String& version)
{
    auto reply = std::make_unique<juce::DynamicObject>();
    reply->setProperty ("pong", nonce);
    reply->setProperty ("app", "Vibe DAW");
    reply->setProperty ("version", version);
    return juce::var (reply.release());
}

std::optional<juce::String> localPathFromFileUrl (const juce::String& url)
{
    if (!url.startsWithIgnoreCase ("file:"))
        return std::nullopt;
    const juce::URL parsed (url);
    if (!parsed.isLocalFile())
        return std::nullopt;
    const auto path = parsed.getLocalFile().getFullPathName();
    if (path.isEmpty() || !juce::File::isAbsolutePath (path))
        return std::nullopt;
    return path;
}

juce::String projectSaveTarget (const juce::String& chosenPath)
{
    if (chosenPath.endsWithIgnoreCase (bridge::projectFolderExtension))
        return chosenPath;
    return chosenPath + bridge::projectFolderExtension;
}

juce::String exportFileExtension (const juce::String& format)
{
    return format == "mp3" ? ".mp3" : ".wav";
}

juce::String exportSaveTarget (const juce::String& chosenPath, const juce::String& format)
{
    const auto extension = exportFileExtension (format);
    if (chosenPath.endsWithIgnoreCase (extension))
        return chosenPath;
    // The other export format's extension (a name typed for the other format) is replaced.
    const auto other = exportFileExtension (format == "mp3" ? "wav" : "mp3");
    if (chosenPath.endsWithIgnoreCase (other))
        return chosenPath.dropLastCharacters (other.length()) + extension;
    return chosenPath + extension;
}

juce::var makeDropEvent (const juce::StringArray& paths, std::optional<DropPosition> position)
{
    juce::Array<juce::var> list;
    for (const auto& path : paths)
        list.add (path);

    auto event = std::make_unique<juce::DynamicObject>();
    event->setProperty ("paths", list);
    if (position.has_value())
    {
        event->setProperty ("x", position->x);
        event->setProperty ("y", position->y);
    }
    return juce::var (event.release());
}

juce::String bridgeSmokeScript (const juce::String& nonce)
{
    // The nonce goes in as an (ASCII) JSON string literal, so it cannot break out of the script. The event goes
    // back as ASCII JSON text, like every vibeShell event (vibe/app/WebViewJson.h).
    const auto nonceLiteral = toAsciiJson (juce::var (nonce));
    return "(function () {\n"
           "  var report = function (payload) {\n"
           "    payload.type = 'bridgePong';\n"
           "    var json = JSON.stringify(payload).replace(/[\\u0080-\\uffff]/g, function (c) {\n"
           "      return '\\\\u' + ('000' + c.charCodeAt(0).toString(16)).slice(-4);\n"
           "    });\n"
           "    window.__JUCE__.backend.emitEvent('vibeShell', json);\n"
           "  };\n"
           "  if (typeof window.vibeNative !== 'object' || window.vibeNative === null ||\n"
           "      typeof window.vibeNative.ping !== 'function') return 'missing';\n"
           "  window.vibeNative.ping(" +
           nonceLiteral +
           ").then(\n"
           "    function (reply) { report({ reply: reply }); },\n"
           "    function (error) { report({ error: String(error) }); });\n"
           "  return 'present';\n"
           "})()";
}

BridgeCheck checkBridgeProbe (const juce::var& evaluationResult)
{
    const auto result = evaluationResult.toString();
    if (result == "present")
        return {true, "window.vibeNative exists in the WebView"};
    if (result == "missing")
        return {false, "window.vibeNative does not exist in the WebView"};
    return {false, "unexpected result of the bridge probe: '" + result.toStdString() + "'"};
}

BridgeCheck checkBridgePong (const juce::var& event, const juce::String& nonce)
{
    if (const auto error = event.getProperty ("error", {}); !error.isVoid())
        return {false, "vibeNative.ping failed: " + error.toString().toStdString()};

    const auto reply = event.getProperty ("reply", {});
    if (!reply.isObject())
        return {false,
                "vibeNative.ping answered without a reply object: " + juce::JSON::toString (event, true).toStdString()};
    const auto pong = reply.getProperty ("pong", {}).toString();
    if (pong != nonce)
        return {false, "vibeNative.ping answered '" + pong.toStdString() + "', expected '" + nonce.toStdString() + "'"};
    return {true, "vibeNative.ping answered " + juce::JSON::toString (reply, true).toStdString()};
}
} // namespace vibe::app
