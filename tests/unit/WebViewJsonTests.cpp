// T-096: payloads crossing the WebView bridge are ASCII JSON text (vibe/app/WebViewJson.h), so non-ASCII text
// survives JUCE's Linux WebView backend, which rebuilds a juce::String from the raw bytes of every message. The
// page side (ui/src/shell/asciiJson.ts, app/bridge/vibeNativeBridge.js) is tested with the same golden text in
// ui/test/asciiJson.test.ts.

#include "vibe/app/NativeBridge.h"
#include "vibe/app/WebViewJson.h"

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <string>

using namespace vibe::app;

namespace
{
juce::String utf8 (const char8_t* text)
{
    return juce::String (juce::CharPointer_UTF8 (reinterpret_cast<const char*> (text)));
}

bool isAscii (const juce::String& text)
{
    return juce::CharPointer_ASCII::isValidString (text.toRawUTF8(), std::numeric_limits<int>::max());
}

/** Also in ui/test/asciiJson.test.ts: what the UI sends for the title "Piosenka żółw — Vibe DAW". */
constexpr const char* titleEventJson = R"({"type":"title","title":"Piosenka \u017c\u00f3\u0142w \u2014 Vibe DAW"})";

/** The message JUCE's page script posts for emitEvent (JSON.stringify({ eventId, payload })), as the app process
    receives it; JUCE parses it and hands `payload` to the event listener. */
juce::var payloadAsJuceDeliversIt (const char* eventId, const char* payloadText)
{
    auto message = std::make_unique<juce::DynamicObject>();
    message->setProperty ("eventId", eventId);
    message->setProperty ("payload", payloadText);
    const auto wire = juce::JSON::toString (juce::var (message.release()), true);
    REQUIRE (isAscii (wire));
    // What juce_WebBrowserComponent_linux.cpp does with the bytes: String (char*, length). ASCII only, or it asserts.
    const juce::String received (wire.toRawUTF8(), wire.getNumBytesAsUTF8());
    return juce::JSON::fromString (received).getProperty ("payload", {});
}
} // namespace

TEST_CASE ("T-096 AC2 a non-ASCII window title reaches the native window unchanged", "[app][bridge]")
{
    const auto expected = utf8 (u8"Piosenka żółw — Vibe DAW");
    REQUIRE (expected.length() == 24);

    const auto event = decodeFromWebView (payloadAsJuceDeliversIt ("vibeShell", titleEventJson));
    const auto title = windowTitleFromShellEvent (event);
    REQUIRE (title.has_value());
    CHECK (*title == expected);
    CHECK (title->toStdString() == std::string (reinterpret_cast<const char*> (u8"Piosenka żółw — Vibe DAW")));

    // Characters above U+FFFF (surrogate pairs) and the em dash of the default title.
    const auto emoji = decodeFromWebView (
        payloadAsJuceDeliversIt ("vibeShell", R"({"type":"title","title":"\ud83c\udfb5 Untitled \u2014 Vibe DAW"})"));
    CHECK (windowTitleFromShellEvent (emoji) == utf8 (u8"🎵 Untitled — Vibe DAW"));
}

TEST_CASE ("T-096 window title: only title events, cut to 256 characters", "[app][bridge]")
{
    CHECK_FALSE (windowTitleFromShellEvent (decodeFromWebView (R"({"type":"error","message":"x"})")).has_value());
    CHECK_FALSE (windowTitleFromShellEvent (decodeFromWebView (R"({"type":"title","title":""})")).has_value());
    CHECK_FALSE (windowTitleFromShellEvent (decodeFromWebView (R"({"type":"title","title":5})")).has_value());
    CHECK_FALSE (windowTitleFromShellEvent (juce::var()).has_value());

    // 300 non-ASCII characters: cut by characters, not bytes.
    const auto longTitle = juce::String::repeatedString (utf8 (u8"ż"), 300);
    auto event = std::make_unique<juce::DynamicObject>();
    event->setProperty ("type", "title");
    event->setProperty ("title", longTitle);
    const auto cut = windowTitleFromShellEvent (decodeFromWebView (encodeForWebView (juce::var (event.release()))));
    REQUIRE (cut.has_value());
    CHECK (cut->length() == maxWindowTitleLength);
    CHECK (*cut == longTitle.substring (0, maxWindowTitleLength));
}

TEST_CASE ("T-096 app payloads to the WebView are ASCII JSON and round-trip non-ASCII text", "[app][bridge]")
{
    const auto path = utf8 (u8"/home/zażółć/Gęślą jaźń 🎵.wav");
    const auto drop = makeDropEvent (juce::StringArray (path), DropPosition{3, 4});

    const auto encoded = encodeForWebView (drop);
    REQUIRE (encoded.isString());
    CHECK (isAscii (encoded.toString()));
    CHECK (encoded.toString().contains (R"(\u017c)"));
    CHECK (encoded.toString().contains (R"(\ud83c\udfb5)"));

    // What JUCE's emitEvent serialises (JSON::toString of our string) is ASCII as well.
    CHECK (isAscii (juce::JSON::toString (encoded, true)));

    const auto decoded = decodeFromWebView (encoded);
    CHECK (decoded.getProperty ("paths", {})[0].toString() == path);
    CHECK (static_cast<int> (decoded.getProperty ("x", {})) == 3);

    // Plain values: a cancelled dialog (void) is "null", a path is a JSON string.
    CHECK (toAsciiJson (juce::var()) == "null");
    CHECK (decodeFromWebView (encodeForWebView (juce::var())).isVoid());
    CHECK (decodeFromWebView (encodeForWebView (path)).toString() == path);
}

TEST_CASE ("T-096 decoding WebView payloads: invalid JSON is void, non-strings pass through", "[app][bridge]")
{
    CHECK (decodeFromWebView ("{not json").isVoid());
    CHECK (decodeFromWebView ("").isVoid());
    CHECK (decodeFromWebView (R"("\ud800")").isVoid()); // lone surrogate: the page replaces these with U+FFFD
    CHECK (decodeFromWebView (R"("a\ufffdb")").toString() == utf8 (u8"a\uFFFDb"));
    CHECK (static_cast<int> (decodeFromWebView (juce::var (7))) == 7);
}

TEST_CASE ("T-096 the bridge script is ASCII and encodes what crosses the bridge", "[app][bridge]")
{
    const juce::String script{juce::CharPointer_UTF8 (nativeBridgeScript())};
    CHECK (isAscii (script));
    CHECK (script.contains ("params.map(toAsciiJson)"));
    CHECK (script.contains ("fromAppJson(event.result)"));

    // The --smoke-test=bridge script sends its event as ASCII JSON text too.
    const auto smoke = bridgeSmokeScript (utf8 (u8"nonce-ż"));
    CHECK (isAscii (smoke));
    CHECK (smoke.contains (R"("nonce-\u017c")"));
    CHECK (smoke.contains ("emitEvent('vibeShell', json)"));
}
