// Vibe DAW desktop app: a JUCE window hosting the React UI (ui/) in a WebView (WebView2 on Windows, WKWebView on
// macOS, WebKitGTK on Linux), with the engine (EngineHost + command layer + WebSocket JSON-RPC server) running
// in-process. The UI talks to the engine over the same WebSocket JSON-RPC bridge as in a browser; the only native
// channel is a one-way status event (`vibeShell`, ui/src/shell/nativeShell.ts) used by --smoke-test, for logging and
// for the window title (T-034).
//
// The built UI is served from disk through JUCE's WebBrowserComponent resource provider (origin
// https://juce.backend on Windows, juce://juce.backend elsewhere), which the engine's Origin policy accepts
// (vibe/rpc/ConnectionPolicy.h).

#include "vibe/EngineHost.h"
#include "vibe/EngineInfo.h"
#include "vibe/app/AppOptions.h"
#include "vibe/app/AudioOutputCheck.h"
#include "vibe/app/UiResources.h"
#include "vibe/app/WindowBounds.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/rpc/RpcServer.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>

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
    explicit ShellBrowser (const Options& options)
        : juce::WebBrowserComponent (options)
    {
    }

    bool pageAboutToLoad (const juce::String& newUrl) override
    {
        if (newUrl.startsWith (getResourceProviderRoot()) || newUrl == "about:blank")
            return true;
        log ("blocked navigation to " + newUrl);
        return false;
    }

    void newWindowAttemptingToLoad (const juce::String& newUrl) override { log ("blocked new window for " + newUrl); }

    bool pageLoadHadNetworkError (const juce::String& errorInfo) override
    {
        log ("page load error: " + errorInfo);
        return true;
    }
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
    const juce::String getApplicationVersion() override { return juce::String (vibe::versionString()); }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise (const juce::String&) override
    {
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
                std::cout << "Vibe DAW " << vibe::versionString() << "\n" << vibe::dependencyVersions() << "\n";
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

        window = std::make_unique<MainWindow> (getApplicationName(), createBrowser());
        log (window->placement().describe());
        log ("engine RPC server on ws://127.0.0.1:" + juce::String (server->port()) + ", UI from " +
             uiDirectory.getFullPathName());
    }

    void shutdown() override
    {
        stopTimer();
        window.reset();
        if (server != nullptr)
            server->stop();
        server.reset();
        dispatcher.reset();
        host.reset();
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
        host = std::make_unique<EngineHost> (hostOptions);
        logAudioDevice();
        dispatcher = std::make_unique<commands::CommandDispatcher> (host->engine());

        // Start with an empty project (like opening a new set), created through the command layer.
        if (const auto created = dispatcher->dispatch ("project.new"); !created.ok())
        {
            return fail ("cannot create the initial project: " + juce::String (created.toJson().dump()));
        }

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

        // Machine-readable, like vibe-engine --headless.
        std::cout << "VIBE_RPC_PORT=" << server->port() << std::endl;
        return true;
    }

    void logAudioDevice()
    {
        const auto& reason = host->audioDeviceFallbackReason();
        if (!reason.empty())
            log ("no system audio output, falling back to the null device (nothing is audible): " +
                 juce::String (reason));
        if (!host->audioDeviceError().empty())
            std::cerr << "VibeDAW: error: no audio device could be opened: " << host->audioDeviceError() << std::endl;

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
        log ("smoke test passed");
        finish (0);
    }

    std::unique_ptr<juce::Component> createBrowser()
    {
        auto browserOptions =
            juce::WebBrowserComponent::Options{}
                .withBackend (juce::WebBrowserComponent::Options::Backend::webview2)
                .withKeepPageLoadedWhenBrowserIsHidden()
                .withNativeIntegrationEnabled()
                .withEventListener (shellEventId, [this] (const juce::var& event) { handleShellEvent (event); })
                .withResourceProvider (
                    [directory =
                         uiDirectory] (const juce::String& path) -> std::optional<juce::WebBrowserComponent::Resource>
                    {
                        if (!isUiDirectory (directory))
                            return missingUiResource();
                        return toBrowserResource (loadUiResource (directory, path));
                    });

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

        auto browser = std::make_unique<ShellBrowser> (browserOptions);
        browser->goToURL (uiStartUrl (juce::WebBrowserComponent::getResourceProviderRoot(), server->port()));
        return browser;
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
            // T-034: project name and unsaved-changes marker, as in the page title.
            const auto title = event.getProperty ("title", {}).toString().substring (0, 256);
            if (window != nullptr && title.isNotEmpty())
                window->setName (title);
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
                if (options.smokeTestKind == SmokeTestKind::audioOutput)
                {
                    finishAudioOutputSmokeTest();
                    return;
                }
                log ("smoke test passed");
                finish (0);
            }
        }
    }

    void timerCallback() override
    {
        stopTimer();
        fail ("smoke test timed out after " + juce::String (options.smokeTestTimeoutSeconds) +
              " s; last UI connection status: " + (lastUiStatus.isEmpty() ? "(none received)" : lastUiStatus));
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
    bool finished = false;

    std::unique_ptr<EngineHost> host;
    std::unique_ptr<commands::CommandDispatcher> dispatcher;
    std::unique_ptr<rpc::RpcServer> server;
    std::unique_ptr<MainWindow> window;
};
} // namespace
} // namespace vibe::app

START_JUCE_APPLICATION (vibe::app::VibeApplication)
