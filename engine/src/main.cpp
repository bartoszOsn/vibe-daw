// vibe-engine: console entry point.
//   --headless  run the engine without window or audio hardware until SIGINT/SIGTERM/SIGHUP (playback runs in
//               real time on the null audio device, T-090), serving the command layer as JSON-RPC 2.0 over WebSocket on
//               127.0.0.1 (engine/rpc)
//   --port N    RPC port (default 7653); 0 picks a free port. The actual port is printed on stdout as a
//               line "VIBE_RPC_PORT=<port>" once the server accepts connections.
//   --exit-on-stdin-eof  (with --headless) also shut down cleanly when stdin reaches end-of-file, so a
//               parent process that holds the write end of a stdin pipe takes the engine down with it
//               even if the parent is killed (used by the MCP server's --spawn-engine)
//   --settings-dir PATH  (with --headless) folder for the engine settings (e.g. the plugin catalogue, T-039)
//               instead of the platform default (~/.config/VibeDAW on Linux); created if missing
//               The same folder holds the autosave settings and recovery entries (T-086).
//   --test-devices  (with --headless) T-069 test devices for headless tests: the test audio device "Vibe Test" (null
//               device pacing, output discarded, two inputs playing --test-audio-input in a loop) instead of the null
//               device, the virtual MIDI input "Vibe Test MIDI In", and the test.injectMidi command. Never used by the
//               desktop app.
//   --test-midi-port NAME  (with --test-devices, repeatable) a further virtual MIDI input, e.g. the control port of a
//               keyboard (T-190)
//   --test-audio-input PATH  (with --test-devices) absolute path of the WAV the test audio input plays (silence
//               if not given)
//   --version   print version information
//   --plugin-scan-worker FORMAT FILE OUTPUT  internal: scan one plugin file in this (child) process and write
//               the result to OUTPUT (vibe::plugins::scanFileInChildProcess starts the engine like this, T-039)

#include "vibe/EngineHost.h"
#include "vibe/EngineInfo.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/TestDeviceCommands.h"
#include "vibe/plugins/PluginScanner.h"
#include "vibe/rpc/RpcServer.h"

#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if JUCE_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>

#include <shellapi.h> // after windows.h
#if defined(_MSC_VER)
#pragma comment(lib, "shell32.lib")
#endif
#else
#include <unistd.h>
#endif

#if JUCE_MAC
namespace juce
{
// Defined in juce_events (juce_MessageManager_mac.mm): creates the shared NSApplication. JUCE calls it
// only from JUCEApplicationBase::main, so a console app must call it itself; otherwise NSApp is nil and
// MessageManager::runDispatchLoop() ([NSApp run]) returns immediately.
void initialiseNSApplication();
} // namespace juce
#endif

namespace
{
// Set from the signal handler; lock-free atomics are async-signal-safe.
std::atomic<int> pendingSignal{0};
static_assert (std::atomic<int>::is_always_lock_free);
// Set by the stdin watcher thread (--exit-on-stdin-eof) when stdin reaches EOF or fails.
std::atomic<bool> stdinClosed{false};

extern "C" void onTerminationSignal (int signalNumber)
{
    pendingSignal.store (signalNumber);
    // A second signal force-quits (default action) if graceful shutdown hangs.
    std::signal (signalNumber, SIG_DFL);
}

#if !JUCE_WINDOWS
extern "C" void onHangUp (int signalNumber)
{
    // Unlike SIGINT and SIGTERM, a second one is no request to quit at once: when a terminal closes, both its shell and
    // the system may signal the engine, and the recovery copy of unsaved work must still be written (T-210).
    pendingSignal.store (signalNumber);
}

/** SIGHUP (the terminal was closed) is a clean shutdown too, unless the engine was started to survive it (nohup). */
bool installHangUpHandler()
{
    struct sigaction action = {};
    if (::sigaction (SIGHUP, nullptr, &action) != 0)
        return false;
    if (action.sa_handler == SIG_IGN)
        return true;
    action = {};
    action.sa_handler = onHangUp;
    action.sa_flags = SA_RESTART;
    sigemptyset (&action.sa_mask); // a macro on macOS, so without ::
    return ::sigaction (SIGHUP, &action, nullptr) == 0;
}
#endif

/** Polls for a termination signal on the message thread and stops the dispatch loop. */
class SignalWatcher final : private juce::Timer
{
public:
    SignalWatcher() { startTimer (50); }
    ~SignalWatcher() override { stopTimer(); }

    SignalWatcher (const SignalWatcher&) = delete;
    SignalWatcher& operator= (const SignalWatcher&) = delete;

private:
    void timerCallback() override
    {
        if (pendingSignal.load() != 0 || stdinClosed.load())
        {
            stopTimer();
            juce::MessageManager::getInstance()->stopDispatchLoop();
        }
    }
};

/** Reads (and discards) stdin until EOF or error, then requests shutdown. Uses the unbuffered OS read
    (not stdio) so a thread still blocked here never holds a FILE lock during process exit. */
void watchStdinUntilEof()
{
    char buffer[256];
    for (;;)
    {
#if JUCE_WINDOWS
        const int n = ::_read (0, buffer, static_cast<unsigned int> (sizeof (buffer)));
#else
        const auto n = ::read (STDIN_FILENO, buffer, sizeof (buffer));
        if (n < 0 && errno == EINTR)
            continue;
#endif
        if (n <= 0)
            break;
    }
    stdinClosed.store (true);
}

/** Options of the headless engine besides the RPC port. */
struct HeadlessOptions
{
    bool exitOnStdinEof = false;
    juce::File settingsDirectory;
    bool testDevices = false;               // T-069
    juce::File testAudioInputFile;          // T-069
    std::vector<std::string> testMidiPorts; // T-190
};

int runHeadless (int port, const HeadlessOptions& options)
{
    const auto& settingsDirectory = options.settingsDirectory;
    if (std::signal (SIGINT, onTerminationSignal) == SIG_ERR || std::signal (SIGTERM, onTerminationSignal) == SIG_ERR)
    {
        std::cerr << "vibe-engine: failed to install signal handlers" << std::endl;
        return 1;
    }

#if !JUCE_WINDOWS
    if (!installHangUpHandler())
    {
        std::cerr << "vibe-engine: failed to install the SIGHUP handler" << std::endl;
        return 1;
    }

    // T-191: stdout and stderr may be pipes of a parent process that is gone (--exit-on-stdin-eof). The next message
    // must then fail, not end the engine before its clean shutdown has saved a recovery copy.
    std::signal (SIGPIPE, SIG_IGN);
#endif

#if JUCE_MAC
    juce::initialiseNSApplication();
#endif
    const juce::ScopedJuceInitialiser_GUI juceInit;

    {
        vibe::EngineHostOptions hostOptions;
        // 48 kHz / 256 samples; T-069: the test devices instead of the plain null device with --test-devices.
        hostOptions.audioDevice =
            options.testDevices ? vibe::AudioDeviceMode::test : vibe::AudioDeviceMode::nullRealtime;
        hostOptions.testAudioInputFile = options.testAudioInputFile;
        hostOptions.testMidiPorts = options.testMidiPorts;
        hostOptions.settingsDirectory = settingsDirectory;
        vibe::EngineHost host (hostOptions);
        if (!host.audioDeviceError().empty())
        {
            std::cerr << "vibe-engine: cannot open the " << (options.testDevices ? "test" : "null")
                      << " audio device: " << host.audioDeviceError() << std::endl;
            return 1;
        }

        if (!host.audioDeviceRestoreError().empty())
            std::cerr << "vibe-engine: " << host.audioDeviceRestoreError() << "; using the default audio device instead"
                      << std::endl;

        vibe::commands::CommandDispatcher dispatcher (host.engine());
        // T-069: test.getDevices, and test.injectMidi with --test-devices (custom commands, not in the schema).
        vibe::commands::registerTestDeviceCommands (dispatcher, host);
        // Start with an empty project (like opening a new set), created through the command layer.
        if (const auto created = dispatcher.dispatch ("project.new"); !created.ok())
        {
            std::cerr << "vibe-engine: cannot create the initial project: " << created.toJson().dump() << std::endl;
            return 1;
        }

        // T-086: autosave unsaved work into the settings folder / project folder; recovery.list offers it after a
        // crash.
        const auto prefsFolder = host.engine().getPropertyStorage().getAppPrefsFolder();
        dispatcher.enableAutosave (
            prefsFolder, vibe::recovery::defaultRecoveryParent (prefsFolder, settingsDirectory != juce::File{}));

        vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{port});

        if (const auto error = server.start())
        {
            std::cerr << "vibe-engine: " << *error << std::endl;
            return 1;
        }

        const SignalWatcher watcher;

        if (options.exitOnStdinEof)
        {
            // Detached: it may stay blocked in read() until the process exits (e.g. after SIGTERM). It only
            // touches the stdinClosed atomic.
            std::thread (watchStdinUntilEof).detach();
        }

        std::cout << "vibe-engine " << vibe::versionString() << ": headless engine running (no window, "
                  << (options.testDevices ? "test audio device with file input and test MIDI input, "
                                          : "null audio device ")
                  << hostOptions.sampleRate << " Hz / " << hostOptions.bufferSize << " samples)" << std::endl;
        // Machine-readable line for tests and the MCP server (port discovery with --port 0).
        std::cout << "VIBE_RPC_PORT=" << server.port() << std::endl;

        juce::MessageManager::getInstance()->runDispatchLoop();

        if (const auto signalNumber = pendingSignal.load(); signalNumber != 0)
            std::cout << "vibe-engine: received signal " << signalNumber << ", shutting down" << std::endl;
        else
            std::cout << "vibe-engine: stdin closed, shutting down" << std::endl;
    }

    std::cout << "vibe-engine: stopped" << std::endl;
    return 0;
}

void printUsage()
{
    std::cout << "Usage: vibe-engine [--headless [--port N] [--exit-on-stdin-eof] [--settings-dir PATH]\n"
                 "                   [--test-devices [--test-audio-input WAV] [--test-midi-port NAME]...]] [--version] "
                 "[--help]\n"
                 "  --headless  run the engine without window or audio hardware (stop with SIGINT/SIGTERM/SIGHUP)\n"
                 "              and serve JSON-RPC over WebSocket on 127.0.0.1\n"
                 "  --port N    RPC port (default "
              << vibe::rpc::defaultRpcPort
              << "; 0 = any free port, printed as VIBE_RPC_PORT=<port>)\n"
                 "  --exit-on-stdin-eof  with --headless: also stop cleanly when stdin reaches end-of-file\n"
                 "  --settings-dir PATH  with --headless: keep the engine settings (plugin catalogue) in this\n"
                 "              absolute folder instead of the platform default\n"
                 "  --test-devices  with --headless: test audio device (file-backed inputs) and virtual MIDI input\n"
                 "              for tests\n"
                 "  --test-audio-input WAV  with --test-devices: absolute path of the file the test input plays\n"
                 "  --test-midi-port NAME  with --test-devices: one more virtual MIDI input with this name\n"
                 "  --version   print version information\n";
}

/** The command-line arguments without the executable name, as Unicode. On Windows `argv` is in the ANSI code page,
    which cannot hold every character of a path (e.g. a user profile folder with Polish letters), so the arguments
    are read from the UTF-16 command line instead. */
juce::StringArray commandLineArguments ([[maybe_unused]] int argc, [[maybe_unused]] char* argv[])
{
    juce::StringArray arguments;
#if JUCE_WINDOWS
    int count = 0;
    if (auto** wide = ::CommandLineToArgvW (::GetCommandLineW(), &count))
    {
        for (int i = 1; i < count; ++i)
            arguments.add (juce::String (wide[i]));
        ::LocalFree (wide);
        return arguments;
    }
#endif
    for (int i = 1; i < argc; ++i)
        arguments.add (juce::String::fromUTF8 (argv[i]));
    return arguments;
}

std::optional<int> parsePort (std::string_view text)
{
    int value = -1;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars (text.data(), end, value);
    if (ec != std::errc() || ptr != end || value < 0 || value > 65535)
        return std::nullopt;
    return value;
}
} // namespace

int main (int argc, char* argv[])
{
    const auto arguments = commandLineArguments (argc, argv);

    // Scanner child process of plugins.scan (T-039): must not start an engine or touch the settings.
    if (const auto exitCode = vibe::plugins::runScanWorkerIfRequested (arguments); exitCode >= 0)
        return exitCode;

    bool headless = false;
    HeadlessOptions headlessOptions;
    auto& settingsDirectory = headlessOptions.settingsDirectory;
    auto& exitOnStdinEof = headlessOptions.exitOnStdinEof;
    int port = vibe::rpc::defaultRpcPort;

    for (int i = 0; i < arguments.size(); ++i)
    {
        const auto argText = arguments[i].toStdString();
        const std::string_view arg (argText);

        if (arg == "--version" || arg == "-v")
        {
            std::cout << "vibe-engine " << vibe::versionString() << "\n" << vibe::dependencyVersions() << "\n";
            return 0;
        }

        if (arg == "--help" || arg == "-h")
        {
            printUsage();
            return 0;
        }

        if (arg == "--headless")
        {
            headless = true;
            continue;
        }

        if (arg == "--exit-on-stdin-eof")
        {
            exitOnStdinEof = true;
            continue;
        }

        if (arg == "--port")
        {
            const auto parsed = i + 1 < arguments.size() ? parsePort (arguments[i + 1].toStdString()) : std::nullopt;
            if (!parsed.has_value())
            {
                std::cerr << "vibe-engine: --port needs a number between 0 and 65535\n";
                return 2;
            }
            port = *parsed;
            ++i;
            continue;
        }

        if (arg == "--settings-dir")
        {
            const auto path = i + 1 < arguments.size() ? arguments[i + 1] : juce::String();
            if (!juce::File::isAbsolutePath (path))
            {
                std::cerr << "vibe-engine: --settings-dir needs an absolute folder path\n";
                return 2;
            }
            settingsDirectory = juce::File (path);
            ++i;
            continue;
        }

        if (arg == "--test-devices")
        {
            headlessOptions.testDevices = true;
            continue;
        }

        if (arg == "--test-midi-port")
        {
            if (i + 1 >= arguments.size() || arguments[i + 1].isEmpty() || arguments[i + 1].containsChar (';'))
            {
                std::cerr << "vibe-engine: --test-midi-port needs a port name (without ';')\n";
                return 2;
            }
            headlessOptions.testMidiPorts.push_back (arguments[++i].toStdString());
            continue;
        }

        if (arg == "--test-audio-input")
        {
            const auto path = i + 1 < arguments.size() ? arguments[i + 1] : juce::String();
            if (!juce::File::isAbsolutePath (path))
            {
                std::cerr << "vibe-engine: --test-audio-input needs an absolute file path\n";
                return 2;
            }
            headlessOptions.testAudioInputFile = juce::File (path);
            ++i;
            continue;
        }

        std::cerr << "vibe-engine: unknown argument '" << arg << "'\n";
        printUsage();
        return 2;
    }

    if (headlessOptions.testAudioInputFile != juce::File() && !headlessOptions.testDevices)
    {
        std::cerr << "vibe-engine: --test-audio-input needs --test-devices\n";
        return 2;
    }

    if (!headlessOptions.testMidiPorts.empty() && !headlessOptions.testDevices)
    {
        std::cerr << "vibe-engine: --test-midi-port needs --test-devices\n";
        return 2;
    }

    if (headless)
        return runHeadless (port, headlessOptions);

    // The windowed desktop app lives in app/ (later milestone); this executable is headless only.
    std::cout << "vibe-engine: windowed mode is provided by the desktop app; use --headless.\n";
    printUsage();
    return 0;
}
