#include "vibe/app/DevToolsCheck.h"

namespace vibe::app
{
juce::String devToolsProbeSetupScript()
{
    return R"((function () {
  var lines = (window.__vibeSmokeConsole = []);
  ["error", "warn"].forEach(function (name) {
    var original = console[name];
    console[name] = function () {
      lines.push(name + " " + Array.prototype.join.call(arguments, " "));
      return original.apply(console, arguments);
    };
  });
})();)";
}

juce::String devToolsProbeScript()
{
    return R"((function () {
  var bridge = window.vibeNative || {};
  var info = bridge.appInfo || {};
  return JSON.stringify({
    canOpen: typeof bridge.openDevTools === "function",
    version: String(info.version),
    channel: String(info.channel),
    engineLines: (window.__vibeSmokeConsole || []).filter(function (line) {
      return line.indexOf("[engine]") >= 0;
    }),
  });
})())";
}

std::optional<DevToolsProbe> parseDevToolsProbe (const juce::var& evaluationResult)
{
    const auto state = juce::JSON::parse (evaluationResult.toString());
    const auto* lines = state.getProperty ("engineLines", {}).getArray();
    if (!state.isObject() || lines == nullptr)
        return std::nullopt;
    DevToolsProbe probe;
    probe.canOpen = state.getProperty ("canOpen", false);
    probe.version = state.getProperty ("version", {}).toString();
    probe.channel = state.getProperty ("channel", {}).toString();
    for (const auto& line : *lines)
        probe.engineLines.add (line.toString());
    return probe;
}

std::optional<std::string> devToolsProblem (const DevToolsProbe& probe, Channel channel, bool canOpen,
                                            std::optional<bool> webViewSetting)
{
    const auto staging = channel == Channel::staging;
    if (probe.channel != channelName (channel) || probe.version != juce::String (displayVersion (channel)))
        return "the UI shows version '" + probe.version.toStdString() + "' of channel '" + probe.channel.toStdString() +
               "'";
    if (webViewSetting.has_value() && *webViewSetting != staging)
        return std::string ("DevTools are ") + (*webViewSetting ? "on" : "off") + " in the WebView's settings";
    if (probe.canOpen != (staging && canOpen))
        return std::string ("the UI ") + (probe.canOpen ? "can" : "cannot") + " open DevTools";
    if (!staging && !probe.engineLines.isEmpty())
        return "engine messages reach the console of a production app";
    return std::nullopt;
}
} // namespace vibe::app
