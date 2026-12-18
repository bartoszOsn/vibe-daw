// vibe-engine: console entry point.
//   --headless  run the engine without window or audio device until SIGINT/SIGTERM, serving the
//               command layer as JSON-RPC 2.0 over WebSocket on 127.0.0.1 (engine/rpc)
//   --port N    RPC port (default 7653); 0 picks a free port. The actual port is printed on stdout as a
//               line "VIBE_RPC_PORT=<port>" once the server accepts connections.
//   --version   print version information

#include "vibe/EngineHost.h"
#include "vibe/EngineInfo.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/rpc/RpcServer.h"

#include <atomic>
#include <charconv>
#include <csignal>
#include <iostream>
#include <optional>
#include <string_view>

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

extern "C" void onTerminationSignal (int signalNumber)
{
    pendingSignal.store (signalNumber);
    // A second signal force-quits (default action) if graceful shutdown hangs.
    std::signal (signalNumber, SIG_DFL);
}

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
        if (pendingSignal.load() != 0)
        {
            stopTimer();
            juce::MessageManager::getInstance()->stopDispatchLoop();
        }
    }
};

int runHeadless (int port)
{
    if (std::signal (SIGINT, onTerminationSignal) == SIG_ERR || std::signal (SIGTERM, onTerminationSignal) == SIG_ERR)
    {
        std::cerr << "vibe-engine: failed to install signal handlers" << std::endl;
        return 1;
    }

#if JUCE_MAC
    juce::initialiseNSApplication();
#endif
    const juce::ScopedJuceInitialiser_GUI juceInit;

    {
        vibe::EngineHost host;
        vibe::commands::CommandDispatcher dispatcher (host.engine());
        // Start with an empty project (like opening a new set), created through the command layer.
        if (const auto created = dispatcher.dispatch ("project.new"); !created.ok())
        {
            std::cerr << "vibe-engine: cannot create the initial project: " << created.toJson().dump() << std::endl;
            return 1;
        }

        vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{port});

        if (const auto error = server.start())
        {
            std::cerr << "vibe-engine: " << *error << std::endl;
            return 1;
        }

        const SignalWatcher watcher;

        std::cout << "vibe-engine " << vibe::versionString() << ": headless engine running (no window, no audio device)"
                  << std::endl;
        // Machine-readable line for tests and the MCP server (port discovery with --port 0).
        std::cout << "VIBE_RPC_PORT=" << server.port() << std::endl;

        juce::MessageManager::getInstance()->runDispatchLoop();

        std::cout << "vibe-engine: received signal " << pendingSignal.load() << ", shutting down" << std::endl;
    }

    std::cout << "vibe-engine: stopped" << std::endl;
    return 0;
}

void printUsage()
{
    std::cout << "Usage: vibe-engine [--headless [--port N]] [--version] [--help]\n"
                 "  --headless  run the engine without window or audio device (stop with SIGINT/SIGTERM)\n"
                 "              and serve JSON-RPC over WebSocket on 127.0.0.1\n"
                 "  --port N    RPC port (default "
              << vibe::rpc::defaultRpcPort
              << "; 0 = any free port, printed as VIBE_RPC_PORT=<port>)\n"
                 "  --version   print version information\n";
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
    bool headless = false;
    int port = vibe::rpc::defaultRpcPort;

    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg (argv[i]);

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

        if (arg == "--port")
        {
            const auto parsed = i + 1 < argc ? parsePort (argv[i + 1]) : std::nullopt;
            if (!parsed.has_value())
            {
                std::cerr << "vibe-engine: --port needs a number between 0 and 65535\n";
                return 2;
            }
            port = *parsed;
            ++i;
            continue;
        }

        std::cerr << "vibe-engine: unknown argument '" << arg << "'\n";
        printUsage();
        return 2;
    }

    if (headless)
        return runHeadless (port);

    // The windowed desktop app lives in app/ (later milestone); this executable is headless only.
    std::cout << "vibe-engine: windowed mode is provided by the desktop app; use --headless.\n";
    printUsage();
    return 0;
}
