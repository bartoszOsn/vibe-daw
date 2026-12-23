// T-098 AC1: the real-time null audio device must not move the test process into another priority class.
// On Windows, juce::Thread::startRealtimeThread calls Process::setPriority (RealtimePriority), which switches the
// whole process to REALTIME_PRIORITY_CLASS for good; parallel ctest processes then starve each other's low-priority
// threads (T-097). The null device starts its thread at the highest normal priority on Windows instead.
// The priority class exists only on Windows: elsewhere this test is skipped (Catch2 SKIP, reported by ctest).
// T-106 (Linux): headless engines run no real-time threads, which starved the message thread on Tracktion's spin waits.

#include "support/TestEngine.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <iostream>

#if JUCE_LINUX
#include <sched.h>
#endif

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace
{
// Restores the process priority class captured at construction (also when a REQUIRE throws).
class ScopedPriorityClassRestore
{
public:
    ScopedPriorityClassRestore()
        : originalClass_{GetPriorityClass (GetCurrentProcess())}
    {
    }
    ~ScopedPriorityClassRestore()
    {
        if (originalClass_ != 0)
            SetPriorityClass (GetCurrentProcess(), originalClass_);
    }
    ScopedPriorityClassRestore (const ScopedPriorityClassRestore&) = delete;
    ScopedPriorityClassRestore& operator= (const ScopedPriorityClassRestore&) = delete;

    [[nodiscard]] DWORD originalClass() const noexcept { return originalClass_; }

private:
    DWORD originalClass_;
};
} // namespace
#endif

TEST_CASE ("T-098 AC1 on Windows the process priority class stays NORMAL after the null device starts",
           "[audio][realtime][windows]")
{
#if JUCE_WINDOWS
    // CI runners may start the test at another class (GitHub Actions: BELOW_NORMAL, inherited). Establish the
    // NORMAL precondition explicitly; the guard restores the original class afterwards, also on failure.
    // The guard is declared before the engine so the engine is torn down first.
    const ScopedPriorityClassRestore priorityClassRestore;
    REQUIRE (priorityClassRestore.originalClass() != 0);
    REQUIRE (SetPriorityClass (GetCurrentProcess(), NORMAL_PRIORITY_CLASS) != 0);
    REQUIRE (GetPriorityClass (GetCurrentProcess()) == NORMAL_PRIORITY_CLASS);

    vibe::test::TestEngine testEngine{vibe::AudioDeviceMode::nullRealtime};
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    auto* device = testEngine.engineHost().nullAudioDevice();
    REQUIRE (device != nullptr);

    // The device thread runs (and plays) ...
    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};
    REQUIRE (dispatcher.dispatch ("project.new", nlohmann::json::object()).ok());
    REQUIRE (dispatcher.dispatch ("transport.play", nlohmann::json::object()).ok());
    const auto callbacksBefore = device->getCallbackCount();
    vibe::test::pumpMessageLoop (300);
    CHECK (device->getCallbackCount() > callbacksBefore);

    // ... without real-time scheduling, so the process priority class is unchanged.
    CHECK_FALSE (device->hasRealtimePriority());
    const auto classAfterStart = GetPriorityClass (GetCurrentProcess());
    CHECK (classAfterStart != REALTIME_PRIORITY_CLASS);
    CHECK (classAfterStart != HIGH_PRIORITY_CLASS);
    REQUIRE (classAfterStart == NORMAL_PRIORITY_CLASS);
    REQUIRE (dispatcher.dispatch ("transport.stop", nlohmann::json::object()).ok());
#else
    SKIP ("Windows only: process priority classes (GetPriorityClass) do not exist on this platform");
#endif
}

#if JUCE_LINUX
namespace
{
/** Pins the calling thread to one CPU; threads it starts meanwhile inherit that. Restores the old affinity. */
class ScopedSingleCpu
{
public:
    ScopedSingleCpu()
    {
        CPU_ZERO (&original);
        valid = sched_getaffinity (0, sizeof (original), &original) == 0;
        cpu_set_t one;
        CPU_ZERO (&one);
        for (std::size_t cpu = 0; cpu < CPU_SETSIZE; ++cpu)
            if (CPU_ISSET (cpu, &original))
            {
                CPU_SET (cpu, &one);
                break;
            }
        valid = valid && sched_setaffinity (0, sizeof (one), &one) == 0;
    }
    ~ScopedSingleCpu()
    {
        if (valid)
            sched_setaffinity (0, sizeof (original), &original);
    }
    ScopedSingleCpu (const ScopedSingleCpu&) = delete;
    ScopedSingleCpu& operator= (const ScopedSingleCpu&) = delete;

    [[nodiscard]] bool pinned() const noexcept { return valid; }

private:
    cpu_set_t original{};
    bool valid = false;
};
} // namespace
#endif

TEST_CASE ("T-106 AC1 the null device's audio thread never starves the message thread on Tracktion's crash-trace lock",
           "[audio][realtime]")
{
#if JUCE_LINUX
    // Root cause of the T-080/T-104 flakes (T-106): Tracktion's CRASH_TRACER pushes onto one global array guarded by a
    // juce::SpinLock, on the message thread (thousands of times while an Edit loads or is destroyed) and on the audio
    // thread (every DeviceManager callback). With a real-time (SCHED_RR) audio thread, a message thread preempted while
    // holding that lock never runs again on its CPU: the audio thread spins (sched_yield does not yield to normal
    // threads) until the kernel's RT throttling (95 % per second) stops it, ~950 ms later. Everything stalls: no audio
    // blocks, no message-thread progress. On a loaded machine the message thread cannot move to another CPU.
    // With one CPU for both threads every preemption inside the lock is such a stall, so this reproduces it at once.
    const ScopedSingleCpu singleCpu;
    REQUIRE (singleCpu.pinned());

    vibe::test::TestEngine testEngine{vibe::AudioDeviceMode::nullRealtime};
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    auto* device = testEngine.engineHost().nullAudioDevice();
    REQUIRE (device != nullptr);
    CHECK_FALSE (device->hasRealtimePriority());

    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};
    REQUIRE (dispatcher.dispatch ("project.new", nlohmann::json::object()).ok());
    REQUIRE (dispatcher.dispatch ("transport.play", nlohmann::json::object()).ok());
    vibe::test::pumpMessageLoop (300);

    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    auto lastIteration = started;
    auto lastCallbackChange = started;
    auto lastCallbacks = device->getCallbackCount();
    Clock::duration longestMessageGap{};
    Clock::duration longestAudioGap{};
    while (Clock::now() - started < std::chrono::seconds (2))
    {
        // What the message thread does while it loads or destroys an Edit: many CRASH_TRACERs.
        for (int i = 0; i < 100; ++i)
            const tracktion::engine::CrashStackTracer tracer (__FILE__, __FUNCTION__, __LINE__, nullptr);

        const auto now = Clock::now();
        longestMessageGap = std::max (longestMessageGap, now - lastIteration);
        lastIteration = now;
        if (const auto callbacks = device->getCallbackCount(); callbacks != lastCallbacks)
        {
            longestAudioGap = std::max (longestAudioGap, now - lastCallbackChange);
            lastCallbacks = callbacks;
            lastCallbackChange = now;
        }
    }
    REQUIRE (dispatcher.dispatch ("transport.stop", nlohmann::json::object()).ok());

    const auto ms = [] (Clock::duration d) { return std::chrono::duration<double, std::milli> (d).count(); };
    std::cout << "T-106 AC1 measurement: one CPU, longest message-thread gap " << ms (longestMessageGap)
              << " ms, longest gap between audio blocks " << ms (longestAudioGap) << " ms, resyncs "
              << device->getResyncCount() << std::endl;
    // The stall was ~950 ms (RT throttling). Sharing one CPU with a busy message thread, the normal-priority audio
    // thread measured 37-61 ms between blocks (the null device catches up), the message thread 1.5-3 ms.
    CHECK (ms (longestMessageGap) < 250.0);
    CHECK (ms (longestAudioGap) < 250.0);
#else
    SKIP ("Linux only: needs sched_setaffinity and SCHED_RR semantics");
#endif
}

TEST_CASE ("T-106 AC1 a headless engine playing a project runs no real-time threads", "[audio][realtime]")
{
#if JUCE_LINUX
    // T-106: real-time threads that spin-wait on state the message thread writes (Tracktion's graph workers at
    // SCHED_RR 99, a real-time audio thread) froze the message thread for ~950 ms on loaded machines. Headless engines
    // use one CPU for audio (no graph workers) and a normal-priority null device thread.
    vibe::test::TestEngine testEngine{vibe::AudioDeviceMode::nullRealtime};
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    CHECK (testEngine.engine().getEngineBehaviour().getNumberOfCPUsToUseForAudio() == 1);

    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};
    REQUIRE (dispatcher.dispatch ("project.new", nlohmann::json::object()).ok());
    for (int i = 0; i < 4; ++i)
    {
        const auto track = dispatcher.dispatch ("track.create", {{"kind", "midi"}, {"name", "Synth"}});
        REQUIRE (track.ok());
        REQUIRE (dispatcher
                     .dispatch ("device.addInstrument",
                                {{"trackId", track.value().at ("track").at ("id")}, {"pluginId", "synth"}})
                     .ok());
    }
    REQUIRE (dispatcher.dispatch ("transport.play", nlohmann::json::object()).ok());
    vibe::test::pumpMessageLoop (400);
    REQUIRE (testEngine.engine().getDeviceManager().deviceManager.getCurrentAudioDevice() != nullptr);

    std::vector<std::string> realtimeThreads;
    for (const auto& task : juce::File ("/proc/self/task").findChildFiles (juce::File::findDirectories, false))
    {
        const auto tid = task.getFileName().getIntValue();
        const auto policy = sched_getscheduler (tid);
        if (policy == SCHED_FIFO || policy == SCHED_RR)
            realtimeThreads.push_back (task.getFileName().toStdString() + " " +
                                       task.getChildFile ("comm").loadFileAsString().trim().toStdString());
    }
    REQUIRE (dispatcher.dispatch ("transport.stop", nlohmann::json::object()).ok());

    for (const auto& thread : realtimeThreads)
        UNSCOPED_INFO ("real-time thread: " << thread);
    CHECK (realtimeThreads.empty());
#else
    SKIP ("Linux only: reads the scheduling policy of every thread of the process");
#endif
}
