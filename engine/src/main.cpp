// vibe-engine: console entry point.
//   --headless  run the engine without window or audio device until SIGINT/SIGTERM
//               (the RPC server is added to this mode by a later task)
//   --version   print version information

#include "vibe/EngineHost.h"
#include "vibe/EngineInfo.h"

#include <atomic>
#include <csignal>
#include <iostream>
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

int runHeadless()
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
        const vibe::EngineHost host;
        const SignalWatcher watcher;

        std::cout << "vibe-engine " << vibe::versionString() << ": headless engine running (no window, no audio device)"
                  << std::endl;

        juce::MessageManager::getInstance()->runDispatchLoop();

        std::cout << "vibe-engine: received signal " << pendingSignal.load() << ", shutting down" << std::endl;
    }

    std::cout << "vibe-engine: stopped" << std::endl;
    return 0;
}

void printUsage()
{
    std::cout << "Usage: vibe-engine [--headless] [--version] [--help]\n"
                 "  --headless  run the engine without window or audio device (stop with SIGINT/SIGTERM)\n"
                 "  --version   print version information\n";
}
} // namespace

int main (int argc, char* argv[])
{
    bool headless = false;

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

        std::cerr << "vibe-engine: unknown argument '" << arg << "'\n";
        printUsage();
        return 2;
    }

    if (headless)
        return runHeadless();

    // The windowed desktop app lives in app/ (later milestone); this executable is headless only.
    std::cout << "vibe-engine: windowed mode is provided by the desktop app; use --headless.\n";
    printUsage();
    return 0;
}
