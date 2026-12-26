// T-035: the desktop bridge (window.vibeNative). The platform-independent parts of the app are tested here: the
// --smoke-test=bridge option, the embedded bridge script, file:// drop navigations, Save As targets and the
// smoke check itself. The WebView part runs in the Windows CI job (--smoke-test=bridge, AC2); the script's
// behaviour in a page is tested by Playwright (ui/e2e/nativeBridge.spec.ts).

#include "vibe/app/AppOptions.h"
#include "vibe/app/NativeBridge.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace vibe::app;

namespace
{
AppOptionsParseResult parse (std::initializer_list<const char*> args)
{
    juce::StringArray array;
    for (const auto* arg : args)
        array.add (arg);
    return parseAppOptions (array);
}

juce::String fileUrlFor (const juce::File& file)
{
    return juce::URL (file).toString (false);
}
} // namespace

TEST_CASE ("T-035 AC2 --smoke-test=bridge selects the bridge smoke test", "[app][bridge]")
{
    const auto bridgeTest = parse ({"--smoke-test=bridge", "--smoke-test-timeout", "60"});
    REQUIRE (bridgeTest.options.has_value());
    CHECK (bridgeTest.options->smokeTest);
    CHECK (bridgeTest.options->smokeTestKind == SmokeTestKind::bridge);

    // The other kinds are unchanged.
    CHECK (parse ({"--smoke-test"}).options->smokeTestKind == SmokeTestKind::ui);
    CHECK (parse ({"--smoke-test=audio-output"}).options->smokeTestKind == SmokeTestKind::audioOutput);

    const auto unknown = parse ({"--smoke-test=bridges"});
    CHECK_FALSE (unknown.options.has_value());
    CHECK (unknown.error.find ("bridge") != std::string::npos);

    CHECK (appUsage().find ("--smoke-test=bridge") != std::string::npos);
}

TEST_CASE ("T-035 AC2 the embedded bridge script defines window.vibeNative with the native function names",
           "[app][bridge]")
{
    const juce::String script (nativeBridgeScript());
    CHECK (script.contains ("window.vibeNative"));
    CHECK (script.contains ("Object.defineProperty(window, \"vibeNative\""));
    for (const auto* name : {bridge::pingFunction, bridge::chooseAudioFileFunction, bridge::chooseProjectToOpenFunction,
                             bridge::chooseProjectSaveLocationFunction, bridge::chooseExportLocationFunction,
                             bridge::readClipboardTextFunction, bridge::filesDroppedEvent})
    {
        INFO (name);
        CHECK (script.contains ("\"" + juce::String (name) + "\""));
    }
    // JUCE's native function protocol.
    CHECK (script.contains ("\"__juce__invoke\""));
    CHECK (script.contains ("\"__juce__complete\""));
    // The raw string literal survived embedding intact (last statement of the file).
    CHECK (script.trimEnd().endsWith ("})();"));
}

TEST_CASE ("T-035 AC2 bridge smoke check: probe, ping reply and nonce", "[app][bridge]")
{
    CHECK (checkBridgeProbe ("present").passed);
    CHECK_FALSE (checkBridgeProbe ("missing").passed);
    CHECK_FALSE (checkBridgeProbe (juce::var()).passed);

    const auto reply = makePingReply ("n-42", "1.2.3");
    CHECK (reply.getProperty ("pong", {}).toString() == "n-42");
    CHECK (reply.getProperty ("app", {}).toString() == "Vibe DAW");
    CHECK (reply.getProperty ("version", {}).toString() == "1.2.3");

    auto event = std::make_unique<juce::DynamicObject>();
    event->setProperty ("type", "bridgePong");
    event->setProperty ("reply", reply);
    const juce::var good (event.release());
    const auto passed = checkBridgePong (good, "n-42");
    CHECK (passed.passed);
    CHECK (passed.message.find ("n-42") != std::string::npos);
    CHECK_FALSE (checkBridgePong (good, "other").passed);

    auto failed = std::make_unique<juce::DynamicObject>();
    failed->setProperty ("type", "bridgePong");
    failed->setProperty ("error", "boom");
    const auto failure = checkBridgePong (juce::var (failed.release()), "n-42");
    CHECK_FALSE (failure.passed);
    CHECK (failure.message.find ("boom") != std::string::npos);

    auto empty = std::make_unique<juce::DynamicObject>();
    empty->setProperty ("type", "bridgePong");
    CHECK_FALSE (checkBridgePong (juce::var (empty.release()), "n-42").passed);

    // The nonce is embedded as a JSON string literal: quotes cannot end the script early.
    const auto script = bridgeSmokeScript ("a'b\"c");
    CHECK (script.contains ("ping(\"a'b\\\"c\")"));
    CHECK (script.contains ("'bridgePong'"));
    CHECK (script.contains ("'vibeShell'"));
}

TEST_CASE ("T-035 a file:// navigation from a dropped file gives its absolute path", "[app][bridge]")
{
    const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("my drums #1.wav");
    const auto url = fileUrlFor (file);
    CHECK (url.startsWith ("file://"));
    CHECK_FALSE (url.contains (" "));
    const auto path = localPathFromFileUrl (url);
    REQUIRE (path.has_value());
    CHECK (*path == file.getFullPathName());

    CHECK_FALSE (localPathFromFileUrl ("https://juce.backend/index.html").has_value());
    CHECK_FALSE (localPathFromFileUrl ("juce://juce.backend/index.html").has_value());
    CHECK_FALSE (localPathFromFileUrl ("about:blank").has_value());
    CHECK_FALSE (localPathFromFileUrl ("").has_value());
}

TEST_CASE ("T-035 Save As target always has the .vibe folder extension", "[app][bridge]")
{
    CHECK (projectSaveTarget ("/home/me/Song") == "/home/me/Song.vibe");
    CHECK (projectSaveTarget ("/home/me/Song.vibe") == "/home/me/Song.vibe");
    CHECK (projectSaveTarget ("C:\\Music\\Song.VIBE") == "C:\\Music\\Song.VIBE");
}

TEST_CASE ("T-085 AC1 Export Audio target always has the extension of the chosen format", "[app][bridge]")
{
    CHECK (exportFileExtension ("wav") == ".wav");
    CHECK (exportFileExtension ("mp3") == ".mp3");
    CHECK (exportFileExtension ("") == ".wav");
    CHECK (exportSaveTarget ("/home/me/Song", "wav") == "/home/me/Song.wav");
    CHECK (exportSaveTarget ("/home/me/Song.wav", "wav") == "/home/me/Song.wav");
    CHECK (exportSaveTarget ("/home/me/Song", "mp3") == "/home/me/Song.mp3");
    CHECK (exportSaveTarget ("C:\\Music\\Song.MP3", "mp3") == "C:\\Music\\Song.MP3");
    // The other format's extension is replaced (export.audio refuses a mismatch).
    CHECK (exportSaveTarget ("/home/me/Song.wav", "mp3") == "/home/me/Song.mp3");
    CHECK (exportSaveTarget ("/home/me/Song.MP3", "wav") == "/home/me/Song.wav");
    CHECK (exportSaveTarget ("/home/me/Song.flac", "wav") == "/home/me/Song.flac.wav");
}

TEST_CASE ("T-035 drop event payload: paths and optional position", "[app][bridge]")
{
    const auto withPosition = makeDropEvent ({"/a/one.wav", "/b/two.wav"}, DropPosition{12, 34});
    const auto* paths = withPosition.getProperty ("paths", {}).getArray();
    REQUIRE (paths != nullptr);
    REQUIRE (paths->size() == 2);
    CHECK ((*paths)[0].toString() == "/a/one.wav");
    CHECK ((*paths)[1].toString() == "/b/two.wav");
    CHECK ((int)withPosition.getProperty ("x", {}) == 12);
    CHECK ((int)withPosition.getProperty ("y", {}) == 34);

    const auto withoutPosition = makeDropEvent ({"/a/one.wav"}, std::nullopt);
    CHECK_FALSE (withoutPosition.hasProperty ("x"));
    CHECK_FALSE (withoutPosition.hasProperty ("y"));
}
