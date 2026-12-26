// Vibe DAW desktop app: a JUCE window hosting the React UI (ui/) in a WebView (WebView2 on Windows, WKWebView on
// macOS, WebKitGTK on Linux), with the engine (EngineHost + command layer + WebSocket JSON-RPC server) running
// in-process. The UI talks to the engine over the same WebSocket JSON-RPC bridge as in a browser. Native channels:
//  - a one-way status event (`vibeShell`, ui/src/shell/nativeShell.ts) used by --smoke-test, for logging and for the
//    window title (T-034);
//  - the desktop bridge `window.vibeNative` (T-035, vibe/app/NativeBridge.h): native file dialogs and the paths of
//    files dropped on the window. It only hands paths to the UI; the UI sends the engine commands itself.
// Plugin editor windows (T-044, vibe/app/PluginEditorWindows.h) are opened by device.openEditor from any client;
// parameter changes made in them are queued as device.setParameter commands on the RPC server (one undo step per
// gesture, broadcast as project.changed).
// Two kinds of the app (T-221, vibe/app/AppChannel.h): only the staging app can open DevTools and sends the engine's
// warnings and errors to the page's console.
// Payloads on both channels are ASCII JSON strings (T-096, vibe/app/WebViewJson.h): JUCE's Linux WebView backend
// cannot pass non-ASCII bytes between the app and its WebKit helper process.
//
// The built UI is served from disk through JUCE's WebBrowserComponent resource provider (origin
// https://juce.backend on Windows, juce://juce.backend elsewhere), which the engine's Origin policy accepts
// (vibe/rpc/ConnectionPolicy.h).

#include "DevTools.h"
#include "vibe/EngineHost.h"
#include "vibe/EngineInfo.h"
#include "vibe/app/AppChannel.h"
#include "vibe/app/AppOptions.h"
#include "vibe/app/AudioOutputCheck.h"
#include "vibe/app/DevToolsCheck.h"
#include "vibe/app/EngineLogForwarder.h"
#include "vibe/app/McpInfoCheck.h"
#include "vibe/app/NativeBridge.h"
#include "vibe/app/PluginEditorWindows.h"
#include "vibe/app/UiResources.h"
#include "vibe/app/WebViewJson.h"
#include "vibe/app/WindowBounds.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/ParameterGestures.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/PluginEditors.h"
#include "vibe/plugins/PluginScanner.h"
#include "vibe/rpc/RpcServer.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <thread>

namespace vibe::app
{
namespace
{
/** Event id of the UI's status messages (ui/src/shell/nativeShell.ts, SHELL_EVENT_ID). */
const juce::Identifier shellEventId{"vibeShell"};

void log (const juce::String& line)
{
    std::cout << "VibeDAW: " << line << std::endl;
}

/** Argument `index` of a vibeNative function call (an ASCII JSON string, vibe/app/WebViewJson.h) as a string;
    empty if missing or not a string. */
juce::String argumentString (const juce::Array<juce::var>& args, int index)
{
    const auto value = index < args.size() ? decodeFromWebView (args[index]) : juce::var();
    return value.isString() ? value.toString() : juce::String();
}

constexpr const char* missingUiPage = R"(<!doctype html>
<html><head><meta charset="utf-8"><title>Vibe DAW</title></head>
<body style="font-family: sans-serif; background: #1e1f22; color: #ddd; padding: 2em">
<h1>Vibe DAW: user interface not found</h1>
<p>The built UI (index.html) was not found next to the application. Build it with
<code>pnpm --filter ui build</code> and rebuild the app, or start the app with <code>--ui-dir &lt;path to ui/dist&gt;</code>.</p>
</body></html>)";

std::optional<juce::WebBrowserComponent::Resource> toBrowserResource (std::optional<UiResource> resource)
{
    if (!resource.has_value())
        return std::nullopt;
    return juce::WebBrowserComponent::Resource{std::move (resource->data), std::move (resource->mimeType)};
}

juce::WebBrowserComponent::Resource missingUiResource()
{
    const juce::String page (missingUiPage);
    const auto* bytes = reinterpret_cast<const std::byte*> (page.toRawUTF8());
    return {std::vector<std::byte> (bytes, bytes + page.getNumBytesAsUTF8()), "text/html; charset=utf-8"};
}

#if JUCE_WINDOWS
/** WebView2 reads extra Chromium switches from this variable when the browser environment is created. The UI
    (origin https://juce.backend, served by the resource provider) connects to the engine on ws://127.0.0.1. Chromium's
    Local/Private Network Access checks may treat that origin as "public" and block or prompt for loopback requests;
    the WebView only ever shows our own UI (navigation elsewhere is blocked), so they are turned off. A value set by
    the user is left alone. */
void configureWebView2Environment()
{
    if (juce::SystemStats::getEnvironmentVariable ("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", {}).isEmpty())
        _wputenv_s (L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
                    L"--disable-features=LocalNetworkAccessChecks,BlockInsecurePrivateNetworkRequests,"
                    L"PrivateNetworkAccessSendPreflights,PrivateNetworkAccessRespectPreflightResults");
}
#endif

/** The WebView. It only ever shows our own UI: navigation to other URLs and pop-up windows are refused. */
class ShellBrowser final : public juce::WebBrowserComponent
{
public:
    /** Called with the path of a local file the WebView tried to open (see pageAboutToLoad). */
    using FileNavigationHandler = std::function<void (const juce::String& path)>;

    ShellBrowser (const Options& options, FileNavigationHandler onFileNavigation)
        : juce::WebBrowserComponent (options)
        , fileNavigationHandler (std::move (onFileNavigation))
    {
    }

    bool pageAboutToLoad (const juce::String& newUrl) override
    {
        if (newUrl.startsWith (getResourceProviderRoot()) || newUrl == "about:blank")
            return true;

        // T-035: a file dropped from the OS on a page that does not handle the drop makes the WebView (WebView2,
        // WKWebView, WebKitGTK) navigate to its file:// URL. Refuse the navigation and hand the path to the UI as
        // a drop instead.
        if (const auto path = localPathFromFileUrl (newUrl); path.has_value())
        {
            log ("file dropped on the WebView: " + *path);
            if (fileNavigationHandler)
                juce::MessageManager::callAsync ([handler = fileNavigationHandler, dropped = *path]
                                                 { handler (dropped); });
            return false;
        }

        log ("blocked navigation to " + newUrl);
        return false;
    }

    void newWindowAttemptingToLoad (const juce::String& newUrl) override { log ("blocked new window for " + newUrl); }

    bool pageLoadHadNetworkError (const juce::String& errorInfo) override
    {
        log ("page load error: " + errorInfo);
        return true;
    }

private:
    FileNavigationHandler fileNavigationHandler;
};

/** The window content: the WebView, filling it, and a target for files dragged from the operating system onto
    the window (T-035) where the native view lets the drop reach the JUCE peer. Dropped paths are passed on. */
class ShellContent final : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    using DropHandler = std::function<void (const juce::StringArray& paths, juce::Point<int> position)>;

    ShellContent (std::unique_ptr<ShellBrowser> webView, DropHandler onDrop)
        : browser (std::move (webView))
        , dropHandler (std::move (onDrop))
    {
        addAndMakeVisible (*browser);
    }

    [[nodiscard]] ShellBrowser& webView() { return *browser; }

    void resized() override { browser->setBounds (getLocalBounds()); }

    bool isInterestedInFileDrag (const juce::StringArray& files) override { return !files.isEmpty(); }

    void filesDropped (const juce::StringArray& files, int x, int y) override
    {
        if (dropHandler)
            dropHandler (files, {x, y});
    }

private:
    std::unique_ptr<ShellBrowser> browser;
    DropHandler dropHandler;
};

WindowRect toWindowRect (const juce::Rectangle<int>& r)
{
    return {r.getX(), r.getY(), r.getWidth(), r.getHeight()};
}

juce::Rectangle<int> toJuce (const WindowRect& r)
{
    return {r.x, r.y, r.width, r.height};
}

/** Where the main window is and the work area of the display it is on, all in logical pixels. */
struct WindowPlacement
{
    WindowRect outer; // client + native frame
    WindowRect workArea;
    std::optional<WindowFrame> frame; // missing while the window manager has not reported it (Linux)

    [[nodiscard]] bool fits() const { return workArea.contains (outer); }

    [[nodiscard]] juce::String describe() const
    {
        auto text = "window bounds " + juce::String (vibe::app::describe (outer)) + " work area " +
                    juce::String (vibe::app::describe (workArea));
        if (frame.has_value())
            text << " (native frame top " << frame->top << " left " << frame->left << " bottom " << frame->bottom
                 << " right " << frame->right << ")";
        else
            text << " (native frame not reported)";
        return text;
    }
};

class MainWindow final : public juce::DocumentWindow
{
public:
    MainWindow (const juce::String& title, std::unique_ptr<juce::Component> content)
        : juce::DocumentWindow (title, juce::Colour (0xff1e1f22), juce::DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar (true);
        setContentOwned (content.release(), false);
        setResizable (true, true);

        // T-093: fit the window (native frame included) into the work area of the primary display. The native
        // frame is only known once the window exists, so place it with an estimate first and correct it after.
        placeOnScreen (estimatedNativeFrame);
        setVisible (true);
        if (const auto frame = nativeFrame(); frame.has_value() && *frame != estimatedNativeFrame)
            placeOnScreen (*frame);
    }

    void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }

    /** The window's current bounds and the work area of the display it is on. */
    [[nodiscard]] WindowPlacement placement() const
    {
        WindowPlacement result;
        result.frame = nativeFrame();
        const auto client = toWindowRect (getScreenBounds());
        result.outer = result.frame.value_or (WindowFrame{}).expand (client);
        const auto& displays = juce::Desktop::getInstance().getDisplays();
        if (const auto* display = displays.getDisplayForRect (toJuce (result.outer)))
            result.workArea = toWindowRect (display->userArea);
        return result;
    }

private:
    [[nodiscard]] std::optional<WindowFrame> nativeFrame() const
    {
        if (auto* peer = getPeer())
            if (const auto frame = peer->getFrameSizeIfPresent())
                return WindowFrame{frame->getTop(), frame->getLeft(), frame->getBottom(), frame->getRight()};
        return std::nullopt;
    }

    void placeOnScreen (const WindowFrame& frame)
    {
        const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
        if (display == nullptr)
        {
            setResizeLimits (minimumWindowSize.width, minimumWindowSize.height, 10000, 10000);
            centreWithSize (preferredWindowSize.width, preferredWindowSize.height);
            return;
        }

        // userArea is in logical (DPI-scaled) pixels and excludes the taskbar / menu bar, like component bounds.
        const auto bounds = computeInitialWindowBounds (toWindowRect (display->userArea), preferredWindowSize,
                                                        minimumWindowSize, frame, defaultWindowMargin);
        // Limits first, so they never force the window larger than the work area.
        setResizeLimits (bounds.minimumClient.width, bounds.minimumClient.height, 10000, 10000);
        // With a native title bar the component bounds are the client area; the OS adds the frame outside.
        setBounds (toJuce (bounds.client));
    }
};

class VibeApplication final : public juce::JUCEApplication, private juce::Timer
{
public:
    const juce::String getApplicationName() override { return "Vibe DAW"; }
    const juce::String getApplicationVersion() override { return juce::String (displayVersion (buildChannel())); }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise (const juce::String&) override
    {
        // Scanner child process of plugins.scan (T-039): the engine starts its own executable to scan each plugin
        // file, so a crashing plugin takes down only the child. No window, no engine, no Dock icon (macOS).
#if JUCE_MAC
        if (getCommandLineParameterArray()[0] == vibe::plugins::scanWorkerFlag)
            juce::Process::setDockIconVisible (false);
#endif
        if (const auto exitCode = vibe::plugins::runScanWorkerIfRequested (getCommandLineParameterArray());
            exitCode >= 0)
        {
            finish (exitCode);
            return;
        }

        const auto parsed = parseAppOptions (getCommandLineParameterArray());
        for (const auto& ignored : parsed.ignored)
            log ("ignoring unknown argument '" + juce::String (ignored) + "'");
        if (!parsed.options.has_value())
        {
            std::cerr << "VibeDAW: " << parsed.error << "\n" << appUsage();
            finish (2);
            return;
        }
        options = *parsed.options;

        if (options.showHelp || options.showVersion)
        {
            if (options.showVersion)
                std::cout << "Vibe DAW " << displayVersion (buildChannel()) << "\n"
                          << "Channel: " << channelName (buildChannel()) << "\n"
                          << vibe::dependencyVersions() << "\n";
            if (options.showHelp)
                std::cout << appUsage();
            finish (0);
            return;
        }

        if (options.smokeTest)
        {
            // Own settings and WebView profile, removed on exit: a smoke test leaves no trace.
            scratchDirectory = juce::File::createTempFile ("vibedaw-smoke");
            scratchDirectory.createDirectory();
            startTimer (options.smokeTestTimeoutSeconds * 1000);
            log ("smoke test started (timeout " + juce::String (options.smokeTestTimeoutSeconds) + " s)");
        }

        if (buildChannel() == Channel::staging)
        {
            engineLog = std::make_unique<EngineLogForwarder> (
                [this] (const juce::var& payload)
                {
                    if (browser != nullptr)
                        browser->emitEventIfBrowserIsVisible (bridge::engineLogEvent, encodeForWebView (payload));
                });
            engineLog->install();
        }
        if (options.smokeTest && options.smokeTestKind == SmokeTestKind::devTools)
            logFromAnotherThread ("*** ERROR: smoke test: before the page");

        if (!startEngine())
            return;

        uiDirectory = options.uiDirectory.value_or (
            bundledUiDirectory (juce::File::getSpecialLocation (juce::File::currentExecutableFile)));
        if (!isUiDirectory (uiDirectory))
        {
            log ("built UI not found in " + uiDirectory.getFullPathName());
            if (options.smokeTest)
            {
                finish (1);
                return;
            }
        }

        window = std::make_unique<MainWindow> (getApplicationName(), createShellContent());
        log (window->placement().describe());
        log ("engine RPC server on ws://127.0.0.1:" + juce::String (server->port()) + ", UI from " +
             uiDirectory.getFullPathName());
    }

    void shutdown() override
    {
        stopTimer();
        // Plugin editor windows close with the project (dispatcher.reset() below); stop recording their gestures.
        if (host != nullptr)
            if (auto* editors = model::pluginEditorHost (host->engine()))
                editors->setParameterGestureHandler ({});
        fileChooser.reset();
        browser = nullptr;
        window.reset();
        if (server != nullptr)
            server->stop();
        server.reset();
        dispatcher.reset();
        host.reset();
        engineLog.reset();
        if (scratchDirectory != juce::File())
            scratchDirectory.deleteRecursively();
    }

    void systemRequestedQuit() override { quit(); }

    void anotherInstanceStarted (const juce::String&) override {}

private:
    bool startEngine()
    {
        EngineHostOptions hostOptions;
        if (scratchDirectory != juce::File())
            hostOptions.settingsDirectory = scratchDirectory.getChildFile ("settings");
        // The system's default output (WASAPI shared / CoreAudio / ALSA); the null device if it cannot be opened.
        hostOptions.audioDevice = AudioDeviceMode::system;
        // T-044: plugin editor windows (device.openEditor).
        hostOptions.pluginEditorHost = [] { return std::make_unique<PluginEditorWindows>(); };
        host = std::make_unique<EngineHost> (hostOptions);
        logAudioDevice();
        dispatcher = std::make_unique<commands::CommandDispatcher> (host->engine());

        // Start with an empty project (like opening a new set), created through the command layer.
        if (const auto created = dispatcher->dispatch ("project.new"); !created.ok())
        {
            return fail ("cannot create the initial project: " + juce::String (created.toJson().dump()));
        }

        // T-086: autosave unsaved work for crash recovery (recovery.list / recovery.restore).
        // Recovery/ goes to the local (not roaming) app data folder on Windows (defaultRecoveryParent).
        const auto prefsFolder = host->engine().getPropertyStorage().getAppPrefsFolder();
        dispatcher->enableAutosave (prefsFolder,
                                    recovery::defaultRecoveryParent (prefsFolder, scratchDirectory != juce::File()));

        const auto requestedPort = options.port.value_or (options.smokeTest ? 0 : rpc::defaultRpcPort);
        server = std::make_unique<rpc::RpcServer> (*dispatcher, rpc::RpcServerOptions{requestedPort});
        auto error = server->start();

        if (error.has_value() && !options.port.has_value() && requestedPort != 0)
        {
            // Default port taken (e.g. a headless engine or another app instance): use any free port.
            log ("port " + juce::String (requestedPort) + " unavailable (" + juce::String (*error) +
                 "), using a free port");
            server = std::make_unique<rpc::RpcServer> (*dispatcher, rpc::RpcServerOptions{0});
            error = server->start();
        }

        if (error.has_value())
            return fail ("cannot start the RPC server: " + juce::String (*error));

        // T-044: a parameter change made in a plugin editor window becomes a device.setParameter command (one undo
        // step), queued behind the clients' requests so that every client gets project.changed.
        if (auto* editors = model::pluginEditorHost (host->engine()))
            editors->setParameterGestureHandler (
                [this] (const model::ParameterGesture& gesture)
                {
                    if (server == nullptr || dispatcher == nullptr)
                        return;
                    log ("plugin editor changed parameter " + juce::String (gesture.parameterId) + " of device " +
                         juce::String (gesture.deviceId) + ": " + juce::String (gesture.before) + " -> " +
                         juce::String (gesture.after));
                    server->submitLocalCommand (commands::parameterGestureMethod,
                                                commands::parameterGestureCommand (dispatcher->context(), gesture));
                });

        // Machine-readable, like vibe-engine --headless.
        std::cout << "VIBE_RPC_PORT=" << server->port() << std::endl;
        return true;
    }

    void logAudioDevice()
    {
        if (const auto& restoreError = host->audioDeviceRestoreError(); !restoreError.empty())
            log (juce::String (restoreError) + "; using the default audio device instead");
        const auto& reason = host->audioDeviceFallbackReason();
        if (!reason.empty() && engineLog != nullptr)
            engineLog->add (EngineLogEntry::Level::warning,
                            "no system audio output, nothing is audible: " + juce::String (reason));
        if (!reason.empty())
            log ("no system audio output, falling back to the null device (nothing is audible): " +
                 juce::String (reason));
        if (!host->audioDeviceError().empty())
        {
            std::cerr << "VibeDAW: error: no audio device could be opened: " << host->audioDeviceError() << std::endl;
            if (engineLog != nullptr)
                engineLog->add (EngineLogEntry::Level::error,
                                "no audio device could be opened: " + juce::String (host->audioDeviceError()));
        }

        if (auto* device = host->engine().getDeviceManager().deviceManager.getCurrentAudioDevice())
            log ("audio device: '" + device->getName() + "' (" + device->getTypeName() + ", " +
                 juce::String (device->getCurrentSampleRate()) + " Hz, " +
                 juce::String (device->getCurrentBufferSizeSamples()) + " samples)");
    }

    /** --smoke-test=audio-output: asks the engine for transport.get (in-process, through the command layer) and
        checks the reported audio output. */
    void finishAudioOutputSmokeTest()
    {
        const auto state = dispatcher->dispatch ("transport.get");
        if (!state.ok())
        {
            fail ("smoke test: transport.get failed: " + juce::String (state.toJson().dump()));
            return;
        }

        AudioOutputCheck check;
        try
        {
            const auto& audioOutput = state.value().at ("audioOutput");
            log ("audio output " + juce::String (audioOutput.dump()));
            check = checkAudioOutput (audioOutput.get<schema::AudioOutput>(), host->audioDeviceFallbackReason());
        }
        catch (const std::exception& e)
        {
            check = {false, std::string ("transport.get has no valid audioOutput: ") + e.what()};
        }

        if (!check.passed)
        {
            fail ("smoke test: " + juce::String (check.message));
            return;
        }
        log ("smoke test: " + juce::String (check.message));

        // T-117 AC1: the registered device types as audio.getDevices (and so the UI and MCP) reports them; Windows CI
        // checks that "ASIO" is among them.
        const auto devices = smokeCommand ("audio.getDevices");
        if (!devices)
            return;
        try
        {
            log ("smoke test: " + juce::String (describeAudioDeviceTypes (devices->get<schema::AudioDevices>())));
        }
        catch (const std::exception& e)
        {
            fail ("smoke test: audio.getDevices returned no valid AudioDevices: " + juce::String (e.what()));
            return;
        }
        log ("smoke test passed");
        finish (0);
    }

    std::unique_ptr<juce::Component> createShellContent()
    {
        using Completion = juce::WebBrowserComponent::NativeFunctionCompletion;
        auto browserOptions =
            juce::WebBrowserComponent::Options{}
                .withBackend (juce::WebBrowserComponent::Options::Backend::webview2)
                .withKeepPageLoadedWhenBrowserIsHidden()
                .withNativeIntegrationEnabled()
                .withEventListener (shellEventId,
                                    [this] (const juce::var& event) { handleShellEvent (decodeFromWebView (event)); })
                // T-035: the desktop bridge, window.vibeNative (vibe/app/NativeBridge.h).
                .withUserScript (appInfoScript (buildChannel(), canOpenDevTools()))
                .withUserScript (juce::String (juce::CharPointer_UTF8 (nativeBridgeScript())))
                .withNativeFunction (bridge::pingFunction,
                                     [] (const juce::Array<juce::var>& args, Completion complete)
                                     {
                                         const auto nonce = argumentString (args, 0);
                                         log ("bridge ping received");
                                         complete (
                                             encodeForWebView (makePingReply (nonce, displayVersion (buildChannel()))));
                                     })
                .withNativeFunction (bridge::readClipboardTextFunction,
                                     [] (const juce::Array<juce::var>&, Completion complete)
                                     { complete (encodeForWebView (juce::SystemClipboard::getTextFromClipboard())); })
                .withNativeFunction (bridge::chooseAudioFileFunction,
                                     [this] (const juce::Array<juce::var>&, Completion complete)
                                     {
                                         chooseFile ("Import audio", {}, bridge::audioFilePatterns,
                                                     juce::FileBrowserComponent::openMode |
                                                         juce::FileBrowserComponent::canSelectFiles,
                                                     std::move (complete));
                                     })
                .withNativeFunction (bridge::chooseProjectToOpenFunction,
                                     [this] (const juce::Array<juce::var>&, Completion complete)
                                     {
                                         chooseFile ("Open project", {}, {},
                                                     juce::FileBrowserComponent::openMode |
                                                         juce::FileBrowserComponent::canSelectDirectories,
                                                     std::move (complete));
                                     })
                .withNativeFunction (
                    bridge::chooseProjectSaveLocationFunction,
                    [this] (const juce::Array<juce::var>& args, Completion complete)
                    {
                        const auto suggested = argumentString (args, 0);
                        const auto start =
                            juce::File::isAbsolutePath (suggested) ? juce::File (suggested) : juce::File();
                        chooseFile ("Save project as", start, "*" + juce::String (bridge::projectFolderExtension),
                                    juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                                        juce::FileBrowserComponent::warnAboutOverwriting,
                                    [complete = std::move (complete)] (const juce::var& chosen)
                                    {
                                        const auto path = decodeFromWebView (chosen);
                                        complete (encodeForWebView (
                                            path.isString() ? juce::var (projectSaveTarget (path.toString())) : path));
                                    });
                    })
                .withNativeFunction (
                    bridge::chooseExportLocationFunction,
                    [this] (const juce::Array<juce::var>& args, Completion complete)
                    {
                        // T-085: File > Export Audio. The suggested path is a file (e.g. next to the project).
                        const auto suggested = argumentString (args, 0);
                        const auto format =
                            argumentString (args, 1) == "mp3" ? juce::String ("mp3") : juce::String ("wav");
                        const auto start =
                            juce::File::isAbsolutePath (suggested) ? juce::File (suggested) : juce::File();
                        chooseFile (
                            "Export audio", start, "*" + exportFileExtension (format),
                            juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                                juce::FileBrowserComponent::warnAboutOverwriting,
                            [complete = std::move (complete), format] (const juce::var& chosen)
                            {
                                const auto path = decodeFromWebView (chosen);
                                complete (encodeForWebView (
                                    path.isString() ? juce::var (exportSaveTarget (path.toString(), format)) : path));
                            });
                    })
                .withResourceProvider (
                    [directory =
                         uiDirectory] (const juce::String& path) -> std::optional<juce::WebBrowserComponent::Resource>
                    {
                        if (!isUiDirectory (directory))
                            return missingUiResource();
                        return toBrowserResource (loadUiResource (directory, path));
                    });

        if (options.smokeTest && options.smokeTestKind == SmokeTestKind::devTools)
            browserOptions = browserOptions.withUserScript (devToolsProbeSetupScript());
        if (buildChannel() == Channel::staging)
            browserOptions = browserOptions
                                 .withEventListener (bridge::engineLogReadyEvent,
                                                     [this] (const juce::var&)
                                                     {
                                                         if (engineLog != nullptr)
                                                             engineLog->pageLoaded();
                                                     })
                                 .withNativeFunction (bridge::openDevToolsFunction,
                                                      [] (const juce::Array<juce::var>&, Completion complete)
                                                      { complete (encodeForWebView (openDevTools())); });

#if JUCE_WINDOWS
        configureWebView2Environment();
        const auto webViewData = scratchDirectory != juce::File()
                                     ? scratchDirectory.getChildFile ("WebView2")
                                     : juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                           .getChildFile ("VibeDAW")
                                           .getChildFile ("WebView2");
        browserOptions = browserOptions.withWinWebView2Options (juce::WebBrowserComponent::Options::WinWebView2{}
                                                                    .withUserDataFolder (webViewData)
                                                                    .withStatusBarDisabled()
                                                                    .withBackgroundColour (juce::Colour (0xff1e1f22)));
#endif

        auto webView = std::make_unique<ShellBrowser> (browserOptions, [this] (const juce::String& path)
                                                       { sendFilesDropped (juce::StringArray (path), std::nullopt); });
        webView->goToURL (uiStartUrl (juce::WebBrowserComponent::getResourceProviderRoot(), server->port()));
        auto content = std::make_unique<ShellContent> (
            std::move (webView), [this] (const juce::StringArray& paths, juce::Point<int> position)
            { sendFilesDropped (paths, DropPosition{position.x, position.y}); });
        browser = &content->webView();
        return content;
    }

    /** Shows a native file dialog and completes `complete` with the chosen absolute path, or null if cancelled.
        One dialog at a time: a second request while one is open completes with null at once. */
    void chooseFile (const juce::String& title, const juce::File& start, const juce::String& patterns, int flags,
                     juce::WebBrowserComponent::NativeFunctionCompletion complete)
    {
        if (fileChooserOpen)
        {
            complete (encodeForWebView (juce::var()));
            return;
        }
        fileChooserOpen = true;
        // A new chooser only once the previous one has finished (a FileChooser must outlive its callback).
        fileChooser = std::make_unique<juce::FileChooser> (title, start, patterns);
        fileChooser->launchAsync (flags,
                                  [this, complete = std::move (complete)] (const juce::FileChooser& chooser)
                                  {
                                      fileChooserOpen = false;
                                      const auto result = chooser.getResult();
                                      complete (encodeForWebView (
                                          result == juce::File() ? juce::var() : juce::var (result.getFullPathName())));
                                  });
    }

    /** Passes files dropped on the window to the UI (window.vibeNative.onFilesDropped). */
    void sendFilesDropped (const juce::StringArray& paths, std::optional<DropPosition> position)
    {
        if (browser == nullptr || paths.isEmpty())
            return;
        log ("files dropped: " + paths.joinIntoString (", "));
        browser->emitEventIfBrowserIsVisible (bridge::filesDroppedEvent,
                                              encodeForWebView (makeDropEvent (paths, position)));
    }

    /** --smoke-test=mcp-info (T-100 AC2): app.getMcpInfo (in-process, through the command layer) must report the MCP
        server bundled with the app, i.e. an existing mcpServerPath inside the app folder. */
    void finishMcpInfoSmokeTest()
    {
        const auto info = smokeCommand ("app.getMcpInfo");
        if (!info)
            return;
        log ("app.getMcpInfo " + juce::String (info->dump()));
        const auto check = checkBundledMcpServer (
            *info, appRootFolder (juce::File::getSpecialLocation (juce::File::currentExecutableFile)));
        if (!check.passed)
        {
            fail ("smoke test: " + juce::String (check.message));
            return;
        }
        log ("smoke test: " + juce::String (check.message));
        log ("smoke test passed");
        finish (0);
    }

    /** Logs as the engine's own threads do. */
    static void logFromAnotherThread (const juce::String& line)
    {
        std::thread ([&line] { juce::Logger::writeToLog (line); }).join();
    }

    /** --smoke-test=devtools (T-221), after the UI has loaded. */
    void startDevToolsSmokeTest()
    {
        probeDevTools (
            [this] (const DevToolsProbe& probe)
            {
                log ("smoke test: " + juce::String (channelName (buildChannel())) + " app " + probe.version +
                     ", engine lines in the console: " + probe.engineLines.joinIntoString (" | "));
                if (const auto problem = devToolsProblem (probe, buildChannel(), canOpenDevTools(), devToolsSetting()))
                {
                    fail ("smoke test: " + juce::String (*problem));
                    return;
                }
                if (const auto problem = browserFunctionsProblem())
                {
                    fail ("smoke test: " + juce::String (*problem));
                    return;
                }
                if (buildChannel() == Channel::staging &&
                    !probe.engineLines.joinIntoString ("\n").contains ("smoke test: before the page"))
                {
                    fail ("smoke test: the engine error from before the page loaded is not in the console");
                    return;
                }
                logFromAnotherThread ("*** ERROR: smoke test: after the page");
                smokeStepStart = juce::Time::getMillisecondCounter();
                // Production: after this time nothing may have arrived.
                afterSmokeDelay (buildChannel() == Channel::staging ? 50 : 1000, [this] { checkLateEngineError(); });
            });
    }

    /** Evaluates devToolsProbeScript() in the page. */
    void probeDevTools (std::function<void (const DevToolsProbe&)> next)
    {
        if (browser == nullptr)
        {
            fail ("smoke test: no WebView");
            return;
        }
        browser->evaluateJavascript (
            devToolsProbeScript(),
            [this, next = std::move (next)] (juce::WebBrowserComponent::EvaluationResult result)
            {
                const auto* value = result.getResult();
                const auto probe = value != nullptr ? parseDevToolsProbe (*value) : std::nullopt;
                if (probe.has_value())
                    next (*probe);
                else
                    fail ("smoke test: the page cannot be read");
            });
    }

    /** An engine error is in the console of the staging app within a second, and never in that of the production app.
     */
    void checkLateEngineError()
    {
        probeDevTools (
            [this] (const DevToolsProbe& probe)
            {
                const auto waited = juce::String (juce::Time::getMillisecondCounter() - smokeStepStart) + " ms";
                const auto arrived = probe.engineLines.joinIntoString ("\n").contains ("smoke test: after the page");
                if (buildChannel() == Channel::production)
                {
                    if (!probe.engineLines.isEmpty())
                    {
                        fail ("smoke test: an engine error is in the console of the production app");
                        return;
                    }
                    log ("smoke test: no DevTools and no engine errors in the page");
                    log ("smoke test passed");
                    finish (0);
                    return;
                }
                if (arrived)
                {
                    log ("smoke test: engine error in the console after " + waited);
                    openDevToolsInSmokeTest();
                    return;
                }
                if (juce::Time::getMillisecondCounter() - smokeStepStart > 1000)
                {
                    fail ("smoke test: an engine error is not in the console after " + waited);
                    return;
                }
                afterSmokeDelay (50, [this] { checkLateEngineError(); });
            });
    }

    /** Opens DevTools as the menu does. */
    void openDevToolsInSmokeTest()
    {
        if (!canOpenDevTools())
        {
            log ("smoke test: DevTools cannot be opened by the app on this system");
            log ("smoke test passed");
            finish (0);
            return;
        }
        browser->evaluateJavascript ("void window.vibeNative.openDevTools();", {});
        smokeStepStart = juce::Time::getMillisecondCounter();
        waitForDevToolsWindow();
    }

    /** Until the window is there; the timeout of the smoke test ends a wait without success. */
    void waitForDevToolsWindow()
    {
        if (!devToolsWindowShown())
        {
            afterSmokeDelay (200, [this] { waitForDevToolsWindow(); });
            return;
        }
        log ("smoke test: DevTools window open after " +
             juce::String (juce::Time::getMillisecondCounter() - smokeStepStart) + " ms");
        log ("smoke test passed");
        finish (0);
    }

    /** --smoke-test=bridge (T-035 AC2), after the UI has loaded: window.vibeNative must exist and answer a ping
        through a native function; the reply arrives as a `bridgePong` shell event (finishBridgeSmokeTest). */
    void startBridgeSmokeTest()
    {
        if (browser == nullptr)
        {
            fail ("smoke test: no WebView");
            return;
        }
        bridgeNonce = "smoke-" + juce::String (juce::Random::getSystemRandom().nextInt64());
        log ("smoke test: probing window.vibeNative");
        browser->evaluateJavascript (bridgeSmokeScript (bridgeNonce),
                                     [this] (juce::WebBrowserComponent::EvaluationResult result)
                                     {
                                         if (const auto* error = result.getError())
                                         {
                                             fail ("smoke test: the bridge probe failed: " + error->message);
                                             return;
                                         }
                                         const auto probe = checkBridgeProbe (*result.getResult());
                                         if (!probe.passed)
                                         {
                                             fail ("smoke test: " + juce::String (probe.message));
                                             return;
                                         }
                                         log ("smoke test: " + juce::String (probe.message));
                                     });
    }

    void finishBridgeSmokeTest (const juce::var& event)
    {
        if (!options.smokeTest || options.smokeTestKind != SmokeTestKind::bridge || bridgeNonce.isEmpty())
            return;
        const auto check = checkBridgePong (event, bridgeNonce);
        if (!check.passed)
        {
            fail ("smoke test: " + juce::String (check.message));
            return;
        }
        log ("smoke test: " + juce::String (check.message));
        log ("smoke test passed");
        finish (0);
    }

    /** Runs a command in-process for the smoke test; fails the smoke test and returns nullopt if it fails. */
    std::optional<nlohmann::json> smokeCommand (std::string_view method,
                                                const nlohmann::json& params = nlohmann::json::object())
    {
        const auto result = dispatcher->dispatch (method, params);
        if (!result.ok())
        {
            fail ("smoke test: " + juce::String (std::string (method)) + " " + juce::String (params.dump()) +
                  " failed: " + juce::String (result.toJson().dump()));
            return std::nullopt;
        }
        return result.value();
    }

    /** The smoke test's device, or nullptr once it is gone. */
    tracktion::Plugin* smokeDevicePlugin()
    {
        auto* project = dispatcher->context().project();
        if (project == nullptr)
            return nullptr;
        const auto location = model::findDevice (project->edit(), smokeDeviceId);
        return location ? location->plugin : nullptr;
    }

    /** The top-level window on screen with this title, or nullptr. */
    static juce::TopLevelWindow* findWindowOnScreen (const juce::String& title)
    {
        for (int i = 0; i < juce::TopLevelWindow::getNumTopLevelWindows(); ++i)
            if (auto* candidate = juce::TopLevelWindow::getTopLevelWindow (i);
                candidate != nullptr && candidate->getName() == title && candidate->isOnDesktop() &&
                candidate->isShowing())
                return candidate;
        return nullptr;
    }

    static bool isResizableWindow (juce::TopLevelWindow& w)
    {
        auto* resizable = dynamic_cast<juce::ResizableWindow*> (&w);
        return resizable != nullptr && resizable->isResizable();
    }

    /** Runs the next step of the plugin editor smoke test after `milliseconds`, so the windows get painted. */
    void afterSmokeDelay (int milliseconds, std::function<void()> step)
    {
        juce::Timer::callAfterDelay (milliseconds,
                                     [this, next = std::move (step)]
                                     {
                                         if (!finished)
                                             next();
                                     });
    }

    /** --smoke-test=plugin-editor (T-044 AC2), after the UI has loaded: scan the plugin, add it to a new track and
        open its editor window through device.openEditor. */
    void startPluginEditorSmokeTest()
    {
        const auto path = options.smokeTestPlugin->getFullPathName().toStdString();
        log ("smoke test: scanning " + juce::String (path));
        const auto scanned = smokeCommand ("plugins.scan", {{"paths", {path}}});
        if (!scanned)
            return;
        std::string pluginId;
        for (const auto& plugin : scanned->at ("plugins"))
            if (plugin.at ("name") == "VibeTestGain")
                pluginId = plugin.at ("id").get<std::string>();
        if (pluginId.empty())
        {
            fail ("smoke test: VibeTestGain not found by plugins.scan: " + juce::String (scanned->dump()));
            return;
        }

        const auto track = smokeCommand ("track.create", {{"kind", "audio"}, {"name", "Editor smoke"}});
        if (!track)
            return;
        const auto device =
            smokeCommand ("device.addEffect", {{"trackId", track->at ("track").at ("id")}, {"pluginId", pluginId}});
        if (!device)
            return;
        smokeDeviceId = device->at ("device").at ("id").get<std::string>();

        auto* plugin = smokeDevicePlugin();
        if (plugin == nullptr)
        {
            fail ("smoke test: the added device is not in the project");
            return;
        }
        smokeEditorTitle = model::editorWindowTitle (*plugin);
        if (smokeEditorTitle != "Editor smoke - VibeTestGain")
        {
            fail ("smoke test: unexpected editor window title '" + smokeEditorTitle + "'");
            return;
        }

        const auto opened = smokeCommand ("device.openEditor", {{"deviceId", smokeDeviceId}});
        if (!opened)
            return;
        if (opened->at ("alreadyOpen") != false)
        {
            fail ("smoke test: device.openEditor reported an open window before opening it: " +
                  juce::String (opened->dump()));
            return;
        }
        log ("smoke test: device.openEditor " + juce::String (opened->dump()));
        afterSmokeDelay (500, [this] { checkPluginEditorOpen(); });
    }

    /** The window is on screen; a parameter gesture in it is recorded; reopening focuses the same window. */
    void checkPluginEditorOpen()
    {
        auto* editorWindow = findWindowOnScreen (smokeEditorTitle);
        if (editorWindow == nullptr)
        {
            fail ("smoke test: no editor window '" + smokeEditorTitle + "' on screen after device.openEditor");
            return;
        }
        const auto bounds = editorWindow->getScreenBounds();
        log ("smoke test: editor window '" + smokeEditorTitle + "' on screen at " + bounds.toString() +
             (isResizableWindow (*editorWindow) ? " (resizable)" : " (fixed size)"));
        if (bounds.getWidth() < 50 || bounds.getHeight() < 30)
        {
            fail ("smoke test: the editor window is too small: " + bounds.toString());
            return;
        }

        // What the host sees when the user drags a control in the plugin's editor: a gesture on the plugin's
        // parameter (VST3 beginEdit / performEdit / endEdit). It must become one undo step (device.setParameter).
        auto* plugin = smokeDevicePlugin();
        const auto parameters =
            plugin != nullptr ? model::hostedDeviceParameters (*plugin) : std::vector<model::HostedDeviceParameter>{};
        if (parameters.empty())
        {
            fail ("smoke test: the device has no parameters");
            return;
        }
        auto& parameter = *parameters.front().parameter;
        smokeParameterId = parameters.front().id;
        smokeParameterBefore = parameter.getValue();
        smokeParameterAfter = smokeParameterBefore > 0.5f ? 0.25f : 0.75f;
        parameter.beginChangeGesture();
        parameter.setValueNotifyingHost (smokeParameterAfter);
        parameter.endChangeGesture();

        const auto reopened = smokeCommand ("device.openEditor", {{"deviceId", smokeDeviceId}});
        if (!reopened)
            return;
        if (reopened->at ("alreadyOpen") != true || findWindowOnScreen (smokeEditorTitle) != editorWindow)
        {
            fail ("smoke test: reopening did not focus the same window: " + juce::String (reopened->dump()));
            return;
        }
        log ("smoke test: device.openEditor again " + juce::String (reopened->dump()));
        afterSmokeDelay (300, [this] { checkPluginEditorGesture(); });
    }

    void checkPluginEditorGesture()
    {
        const auto history = smokeCommand ("edit.getHistory");
        if (!history)
            return;
        if (history->value ("undoDescription", std::string()) != "device.setParameter")
        {
            fail ("smoke test: the editor gesture is not an undo step: " + juce::String (history->dump()));
            return;
        }
        const auto readParameter = [this]() -> std::optional<double>
        {
            const auto value =
                smokeCommand ("device.getParameter", {{"deviceId", smokeDeviceId}, {"parameterId", smokeParameterId}});
            if (!value)
                return std::nullopt;
            return value->at ("parameter").at ("normalized").get<double>();
        };
        const auto changed = readParameter();
        if (!changed)
            return;
        if (!smokeCommand ("edit.undo"))
            return;
        const auto undone = readParameter();
        if (!undone)
            return;
        log ("smoke test: editor gesture recorded as device.setParameter (" + juce::String (*changed) +
             "), undo restored " + juce::String (*undone));
        if (std::abs (*changed - smokeParameterAfter) > 1.0e-4 || std::abs (*undone - smokeParameterBefore) > 1.0e-4)
        {
            fail ("smoke test: expected " + juce::String (smokeParameterAfter) + " then " +
                  juce::String (smokeParameterBefore));
            return;
        }

        const auto closed = smokeCommand ("device.closeEditor", {{"deviceId", smokeDeviceId}});
        if (!closed)
            return;
        if (closed->at ("wasOpen") != true)
        {
            fail ("smoke test: device.closeEditor did not close an open window: " + juce::String (closed->dump()));
            return;
        }
        log ("smoke test: device.closeEditor " + juce::String (closed->dump()));
        afterSmokeDelay (300, [this] { checkPluginEditorClosed(); });
    }

    /** The window is gone; reopen it and remove the device, which must close it. */
    void checkPluginEditorClosed()
    {
        if (findWindowOnScreen (smokeEditorTitle) != nullptr)
        {
            fail ("smoke test: the editor window is still on screen after device.closeEditor");
            return;
        }
        const auto closedAgain = smokeCommand ("device.closeEditor", {{"deviceId", smokeDeviceId}});
        if (!closedAgain)
            return;
        if (closedAgain->at ("wasOpen") != false)
        {
            fail ("smoke test: closing a closed editor reported an open window");
            return;
        }

        const auto opened = smokeCommand ("device.openEditor", {{"deviceId", smokeDeviceId}});
        if (!opened)
            return;
        if (opened->at ("alreadyOpen") != false || findWindowOnScreen (smokeEditorTitle) == nullptr)
        {
            fail ("smoke test: the editor window did not open again: " + juce::String (opened->dump()));
            return;
        }
        if (!smokeCommand ("device.remove", {{"deviceId", smokeDeviceId}}))
            return;
        afterSmokeDelay (300,
                         [this]
                         {
                             if (findWindowOnScreen (smokeEditorTitle) != nullptr)
                             {
                                 fail ("smoke test: the editor window is still on screen after device.remove");
                                 return;
                             }
                             log ("smoke test: device.remove closed the editor window");
                             log ("smoke test passed");
                             finish (0);
                         });
    }

    /** Status messages from the UI (ui/src/shell/nativeShell.ts). */
    void handleShellEvent (const juce::var& event)
    {
        const auto type = event.getProperty ("type", {}).toString();

        if (type == "connectionStatus")
        {
            lastUiStatus = event.getProperty ("status", {}).toString();
            log ("UI engine connection: " + lastUiStatus);
        }
        else if (type == "error")
        {
            log ("UI error: " + event.getProperty ("message", {}).toString());
        }
        else if (type == "title")
        {
            // T-034: project name and unsaved-changes marker, as in the page title. Non-ASCII text (the em dash)
            // arrives intact since T-096.
            if (const auto title = windowTitleFromShellEvent (event); title.has_value() && window != nullptr)
            {
                window->setName (*title);
                log ("window title: " + window->getName());
                // The project's title follows projectLoaded; the ones before it are just "Vibe DAW".
                if (projectLoadedForSmokeTest)
                {
                    projectTitleReceived = true;
                    continueSmokeTest();
                }
            }
        }
        else if (type == "bridgePong")
        {
            finishBridgeSmokeTest (event);
        }
        else if (type == "projectLoaded")
        {
            const auto clients = server != nullptr ? server->clientCount() : 0;
            log ("UI received project.get over the WebSocket bridge (" +
                 event.getProperty ("trackCount", 0).toString() + " tracks, " + juce::String ((int)clients) +
                 " RPC client(s) connected)");

            if (options.smokeTest)
            {
                if (clients == 0)
                {
                    fail ("smoke test: the UI reported a project but no RPC client is connected");
                    return;
                }
                // T-093 AC2: the window (native frame included) must lie inside the display's work area.
                if (window == nullptr)
                {
                    fail ("smoke test: no main window");
                    return;
                }
                const auto placement = window->placement();
                log (placement.describe());
                if (!placement.fits())
                {
                    fail ("smoke test: the window does not fit inside the work area: " + placement.describe());
                    return;
                }
                projectLoadedForSmokeTest = true;
                continueSmokeTest();
            }
        }
    }

    /** Smoke test, once the UI has reported the project and then (T-096) the project's window title, whose em
        dash must cross the WebView bridge intact: finishes the plain UI test or starts the next step of the other
        kinds. */
    void continueSmokeTest()
    {
        if (!options.smokeTest || !projectLoadedForSmokeTest || !projectTitleReceived || smokeTestContinued)
            return;
        smokeTestContinued = true;
        if (options.smokeTestKind == SmokeTestKind::audioOutput)
        {
            finishAudioOutputSmokeTest();
            return;
        }
        if (options.smokeTestKind == SmokeTestKind::bridge)
        {
            startBridgeSmokeTest();
            return;
        }
        if (options.smokeTestKind == SmokeTestKind::pluginEditor)
        {
            startPluginEditorSmokeTest();
            return;
        }
        if (options.smokeTestKind == SmokeTestKind::mcpInfo)
        {
            finishMcpInfoSmokeTest();
            return;
        }
        if (options.smokeTestKind == SmokeTestKind::devTools)
        {
            startDevToolsSmokeTest();
            return;
        }
        log ("smoke test passed");
        finish (0);
    }

    void timerCallback() override
    {
        stopTimer();
        fail ("smoke test timed out after " + juce::String (options.smokeTestTimeoutSeconds) +
              " s; last UI connection status: " + (lastUiStatus.isEmpty() ? "(none received)" : lastUiStatus) +
              (projectTitleReceived ? juce::String() : juce::String ("; no project window title received")));
    }

    /** Logs the error and exits with 1 in smoke-test mode; otherwise shows it and quits. Returns false. */
    bool fail (const juce::String& message)
    {
        std::cerr << "VibeDAW: error: " << message << std::endl;
        if (options.smokeTest)
        {
            finish (1);
        }
        else
        {
            juce::NativeMessageBox::showAsync (
                juce::MessageBoxOptions::makeOptionsOk (juce::MessageBoxIconType::WarningIcon, "Vibe DAW", message),
                [this] (int) { finish (1); });
        }
        return false;
    }

    void finish (int exitCode)
    {
        if (finished)
            return;
        finished = true;
        stopTimer();
        setApplicationReturnValue (exitCode);
        quit();
    }

    AppOptions options;
    juce::File scratchDirectory;
    juce::File uiDirectory;
    juce::String lastUiStatus;
    juce::String bridgeNonce;
    std::string smokeDeviceId;         // --smoke-test=plugin-editor
    juce::String smokeEditorTitle;     // --smoke-test=plugin-editor
    std::string smokeParameterId;      // --smoke-test=plugin-editor
    float smokeParameterBefore = 0.0f; // --smoke-test=plugin-editor
    float smokeParameterAfter = 0.0f;  // --smoke-test=plugin-editor
    juce::uint32 smokeStepStart = 0;   // --smoke-test=devtools
    bool projectLoadedForSmokeTest = false;
    bool projectTitleReceived = false;
    bool smokeTestContinued = false;
    bool finished = false;
    std::unique_ptr<juce::FileChooser> fileChooser;
    bool fileChooserOpen = false;

    /** Staging only (T-221). Destroyed after the engine, whose shutdown may still log. */
    std::unique_ptr<EngineLogForwarder> engineLog;
    std::unique_ptr<EngineHost> host;
    std::unique_ptr<commands::CommandDispatcher> dispatcher;
    std::unique_ptr<rpc::RpcServer> server;
    std::unique_ptr<MainWindow> window;
    /** The WebView inside `window` (not owned). */
    ShellBrowser* browser = nullptr;
};
} // namespace
} // namespace vibe::app

START_JUCE_APPLICATION (vibe::app::VibeApplication)
