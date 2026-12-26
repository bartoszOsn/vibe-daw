#pragma once

#include "vibe/app/AppChannel.h"

#include <juce_core/juce_core.h>

#include <optional>
#include <string>

namespace vibe::app
{
/** The desktop bridge (T-035): `window.vibeNative` in the WebView, defined by a script the app injects
    (app/bridge/vibeNativeBridge.js) on top of JUCE's native integration. It offers native file dialogs and the
    paths of files dropped on the window; the UI then sends the engine commands itself over the WebSocket
    JSON-RPC bridge, so every state change still goes through the command layer. The contract on the UI side
    is ui/src/shell/vibeNative.ts. Everything here is platform independent and unit-tested; the WebView part
    is exercised by --smoke-test=bridge in the Windows CI job. */
namespace bridge
{
/** Native functions registered with WebBrowserComponent::Options::withNativeFunction. */
inline constexpr const char* pingFunction = "vibeNative_ping";
inline constexpr const char* chooseAudioFileFunction = "vibeNative_chooseAudioFile";
inline constexpr const char* chooseProjectToOpenFunction = "vibeNative_chooseProjectToOpen";
inline constexpr const char* chooseProjectSaveLocationFunction = "vibeNative_chooseProjectSaveLocation";
/** T-085: native save dialog for File > Export Audio (arguments: suggested path, format "wav" or "mp3"). */
inline constexpr const char* chooseExportLocationFunction = "vibeNative_chooseExportLocation";
/** T-157: the text on the system's clipboard, for Paste in the menu of text fields. */
inline constexpr const char* readClipboardTextFunction = "vibeNative_readClipboardText";

/** Event sent to the WebView when files are dropped on the window: { paths: string[], x?: number, y?: number }
    (x, y in CSS pixels of the page, when known). */
inline constexpr const char* filesDroppedEvent = "vibeNativeDrop";

/** T-221, staging app only: opens the WebView's DevTools; answers whether that worked. */
inline constexpr const char* openDevToolsFunction = "vibeNative_openDevTools";
/** T-221, staging app only: warnings and errors of the engine for the page's console (EngineLogForwarder's payload). */
inline constexpr const char* engineLogEvent = "vibeEngineLog";
/** T-221, staging app only: the page tells the app that it listens to engineLogEvent (after every load). */
inline constexpr const char* engineLogReadyEvent = "vibeEngineLogReady";

/** File patterns of the native "Import audio" dialog (the formats clip.importAudio accepts;
    ui/src/files/filePicker.ts AUDIO_FILE_EXTENSIONS). */
inline constexpr const char* audioFilePatterns = "*.wav;*.aif;*.aiff;*.flac";

/** Extension of a project folder (project.save and project.open require it). */
inline constexpr const char* projectFolderExtension = ".vibe";
} // namespace bridge

/** The script that defines `window.vibeNative`, injected with WebBrowserComponent::Options::withUserScript. */
[[nodiscard]] const char* nativeBridgeScript();

/** T-221: script to run before nativeBridgeScript(): it tells it (window.__vibeAppInfo) the version and the channel,
   and whether the UI can open DevTools. */
[[nodiscard]] juce::String appInfoScript (Channel channel, bool canOpenDevTools);

/** Reply of vibeNative.ping(nonce): { pong: nonce, app: "Vibe DAW", version }. */
[[nodiscard]] juce::var makePingReply (const juce::String& nonce, const juce::String& version);

/** The absolute path a file:// URL points to (percent-decoded), or nothing for any other URL. A WebView navigates
    to such a URL when a file from the operating system is dropped on a page that does not handle the drop; the
    app turns that navigation into a drop event instead (and refuses it). */
[[nodiscard]] std::optional<juce::String> localPathFromFileUrl (const juce::String& url);

/** Where Save As writes the project: the chosen path, with the ".vibe" folder extension added when missing. */
[[nodiscard]] juce::String projectSaveTarget (const juce::String& chosenPath);

/** The file extension (".wav" or ".mp3") of an export.audio format ("wav" or "mp3"); ".wav" for anything else. */
[[nodiscard]] juce::String exportFileExtension (const juce::String& format);

/** Where Export Audio writes (T-085): the chosen path, with the format's extension (".wav" / ".mp3") added when
    the path does not already end in it (export.audio requires the extension to match the format); the other
    format's extension is replaced. */
[[nodiscard]] juce::String exportSaveTarget (const juce::String& chosenPath, const juce::String& format);

/** Where files were dropped, in CSS pixels of the page (= logical pixels of the WebView component). */
struct DropPosition
{
    int x = 0;
    int y = 0;
};

/** The drop event payload sent to the WebView (see bridge::filesDroppedEvent). */
[[nodiscard]] juce::var makeDropEvent (const juce::StringArray& paths, std::optional<DropPosition> position);

/** Script --smoke-test=bridge evaluates in the WebView once the UI has loaded: it returns "present" if
    window.vibeNative exists (or "missing"), calls vibeNative.ping(nonce) and reports the reply to the app as a
    `vibeShell` event { type: "bridgePong", reply } (or { type: "bridgePong", error } if the call failed). */
[[nodiscard]] juce::String bridgeSmokeScript (const juce::String& nonce);

/** Outcome of a --smoke-test=bridge step. */
struct BridgeCheck
{
    bool passed = false;
    /** One line for the log. */
    std::string message;
};

/** Checks what bridgeSmokeScript() evaluated to (the synchronous part: is the object there). */
[[nodiscard]] BridgeCheck checkBridgeProbe (const juce::var& evaluationResult);

/** Checks the `bridgePong` event: the ping must have answered with the nonce that was sent. */
[[nodiscard]] BridgeCheck checkBridgePong (const juce::var& event, const juce::String& nonce);
} // namespace vibe::app
