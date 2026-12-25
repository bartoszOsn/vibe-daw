// T-221: the staging and the production app. What a page and the WebView must look like is checked here for both kinds;
// the real WebView2 is checked by --smoke-test=devtools in the Windows CI.

#include "vibe/EngineInfo.h"
#include "vibe/app/AppChannel.h"
#include "vibe/app/AppOptions.h"
#include "vibe/app/DevToolsCheck.h"
#include "vibe/app/NativeBridge.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace vibe::app;

namespace
{
DevToolsProbe pageOf (Channel channel, bool canOpen)
{
    DevToolsProbe probe;
    probe.canOpen = canOpen;
    probe.version = displayVersion (channel);
    probe.channel = channelName (channel);
    return probe;
}
} // namespace

TEST_CASE ("T-221 AC4 the version of a staging app names the channel", "[app][channel]")
{
    const std::string version (vibe::versionString());
    CHECK (displayVersion (Channel::staging) == version + " (staging)");
    CHECK (displayVersion (Channel::production) == version);
    // The build switch reached the code.
    CHECK (std::string (channelName (buildChannel())) == VIBE_EXPECTED_CHANNEL);
}

TEST_CASE ("T-221 AC2 AC4 the page learns the version, and about DevTools only in staging", "[app][channel]")
{
    const auto info = [] (Channel channel, bool canOpen)
    {
        const auto script = appInfoScript (channel, canOpen);
        const juce::String start ("window.__vibeAppInfo = ");
        REQUIRE (script.startsWith (start));
        return juce::JSON::parse (script.substring (start.length()).dropLastCharacters (1));
    };
    const auto staging = info (Channel::staging, true);
    CHECK (staging["version"].toString() == juce::String (displayVersion (Channel::staging)));
    CHECK (staging["channel"].toString() == "staging");
    CHECK (staging["devTools"].equals (true));
    CHECK (info (Channel::staging, false)["devTools"].equals (false)); // not on Windows

    const auto production = info (Channel::production, true);
    CHECK (production["channel"].toString() == "production");
    CHECK (production["devTools"].equals (false));
}

TEST_CASE ("T-221 AC2 --smoke-test=devtools tells a staging from a production app", "[app][channel]")
{
    juce::StringArray arguments ("--smoke-test=devtools");
    const auto parsed = parseAppOptions (arguments);
    REQUIRE (parsed.options.has_value());
    CHECK (parsed.options->smokeTest);
    CHECK (parsed.options->smokeTestKind == SmokeTestKind::devTools);
    CHECK (appUsage().find ("--smoke-test=devtools") != std::string::npos);

    // Staging on Windows, and on a system without a call for DevTools.
    CHECK_FALSE (devToolsProblem (pageOf (Channel::staging, true), Channel::staging, true, true).has_value());
    CHECK_FALSE (devToolsProblem (pageOf (Channel::staging, false), Channel::staging, false, {}).has_value());
    CHECK (devToolsProblem (pageOf (Channel::staging, false), Channel::staging, true, true).has_value());
    CHECK (devToolsProblem (pageOf (Channel::staging, true), Channel::staging, true, false).has_value());

    // Production: no entry, off in the WebView, no engine messages.
    auto page = pageOf (Channel::production, false);
    CHECK_FALSE (devToolsProblem (page, Channel::production, false, false).has_value());
    CHECK (devToolsProblem (page, Channel::production, false, true).has_value());
    CHECK (devToolsProblem (page, Channel::staging, true, true).has_value());
    page.engineLines.add ("error [engine] x");
    CHECK (devToolsProblem (page, Channel::production, false, false).has_value());
    CHECK (devToolsProblem (pageOf (Channel::production, true), Channel::production, false, false).has_value());

    const auto probe = parseDevToolsProbe (
        R"json({"canOpen":true,"version":"1 (staging)","channel":"staging","engineLines":["error [engine] a"]})json");
    REQUIRE (probe.has_value());
    CHECK (probe->canOpen);
    CHECK (probe->version == "1 (staging)");
    CHECK (probe->channel == "staging");
    CHECK (probe->engineLines == juce::StringArray ("error [engine] a"));
    CHECK_FALSE (parseDevToolsProbe ({}).has_value());
}
