// T-098 AC1: the real-time null audio device must not move the test process into another priority class.
// On Windows, juce::Thread::startRealtimeThread calls Process::setPriority (RealtimePriority), which switches the
// whole process to REALTIME_PRIORITY_CLASS for good; parallel ctest processes then starve each other's low-priority
// threads (T-097). The null device starts its thread at the highest normal priority on Windows instead.
// The priority class exists only on Windows: elsewhere this test is skipped (Catch2 SKIP, reported by ctest).
// T-106 (Linux): headless engines run no real-time threads, which starved the message thread on Tracktion's spin waits.
// T-113 (split from T-111): Tracktion's CRASH_TRACER is patched to record nothing (cmake/Dependencies.cmake), so
// real-time threads of the desktop app (system audio device, Tracktion's graph workers) no longer spin on its lock.
// T-113 AC1 is the unit test "T-113 AC1 ..." below (runs in ctest on every platform).
// T-113 AC2 is the 1-CPU real-time stress test "T-113 AC2 ...", tagged hidden ([.][stress][realtime]) so ctest never
// runs it: it is evidence-only, run by hand for the T-113 report (`vibe-tests "[stress]"`, with gdb). It still fails
// in about 1 run in 40 on a different Tracktion spin lock (VolumeAndPanPlugin::vcaTrackLock and other spin waits,
// T-111, post-MVP), which is outside T-113; its 50 ms threshold stays as it is.

#include "support/AllocationCounter.h"
#include "support/TestEngine.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#if JUCE_LINUX
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

// T-113: defined by Vibe's patched copy of tracktion_CrashTracer.cpp (cmake/Dependencies.cmake). Linking fails if the
// unpatched tracer is compiled in.
extern "C" int vibeTracktionCrashTracerPatched();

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
    /** The CPUs the thread could use before (the pinned one included). */
    [[nodiscard]] const cpu_set_t& originalCpus() const noexcept { return original; }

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

TEST_CASE ("T-113 AC1 CRASH_TRACER records nothing: no lock and no allocation on the audio thread", "[audio][realtime]")
{
    // Unpatched, every CrashStackTracer (CRASH_TRACER, CRASH_TRACER_PLUGIN) adds itself to one process-wide
    // juce::Array under a juce::SpinLock, also on the audio thread (DeviceManager callback, ExternalPlugin), and the
    // array allocates beyond 64 entries. The patched push/pop do nothing, so the stack the dump functions read stays
    // empty however many tracers are alive, on any thread. The empty stack is the main evidence: the unpatched
    // juce::Array grows with realloc, which vibe::test::ScopedAllocationCount does not see (it counts operator new).
    // The count below additionally proves that constructing and destroying tracers calls no operator new.
    using tracktion::engine::CrashStackTracer;
    CHECK (vibeTracktionCrashTracerPatched() == 1);

    const auto stackIsEmpty = []
    {
        juce::MemoryOutputStream dump;
        CrashStackTracer::dump (dump);
        return CrashStackTracer::getCrashedPlugins().isEmpty() &&
               CrashStackTracer::getCrashedPlugin (juce::Thread::getCurrentThreadId()).isEmpty() &&
               CrashStackTracer::getCrashLocation (juce::Thread::getCurrentThreadId()) == "UnknownLocation" &&
               !dump.toString().contains ("Thread");
    };

    {
        // More than the 64 preallocated entries: unpatched, the 65th would allocate. The tracers live in storage
        // reserved before counting, so the count sees only what CrashStackTracer itself allocates.
        std::array<std::optional<CrashStackTracer>, 100> nested;
        long allocations = -1;
        {
            const vibe::test::ScopedAllocationCount counter;
            CRASH_TRACER_PLUGIN ("T-113 plugin")
            for (auto& tracer : nested)
                tracer.emplace (__FILE__, __FUNCTION__, __LINE__, "T-113 nested");
            allocations = counter.count();
        }
        CHECK (allocations == 0);
        CHECK (stackIsEmpty());
        {
            const vibe::test::ScopedAllocationCount counter;
            for (auto& tracer : nested)
                tracer.reset();
            allocations = counter.count();
        }
        CHECK (allocations == 0);
    }

    // The same on another thread (as on the audio thread, where a system device calls DeviceManager's callback).
    std::atomic<bool> emptyOnThread{false};
    std::atomic<long> allocationsOnThread{-1};
    std::thread otherThread (
        [&]
        {
            {
                const vibe::test::ScopedAllocationCount counter;
                {
                    const CrashStackTracer plugin (__FILE__, __FUNCTION__, __LINE__, "T-113 audio thread");
                    const CrashStackTracer plain (__FILE__, __FUNCTION__, __LINE__, nullptr);
                }
                allocationsOnThread = counter.count();
            }
            CRASH_TRACER_PLUGIN ("T-113 audio thread")
            emptyOnThread = CrashStackTracer::getCrashedPlugins().isEmpty();
        });
    otherThread.join();
    CHECK (allocationsOnThread.load() == 0);
    CHECK (emptyOnThread.load());
    CHECK (stackIsEmpty());
}

#if JUCE_LINUX
namespace
{
/** Total time (ns) the thread `tid` of this process has waited on a run queue (runnable but not running), from
    /proc/self/task/<tid>/schedstat ("<on-cpu ns> <run-queue wait ns> <timeslices>"). -1 if unavailable. The kernel
    adds a wait when the thread gets the CPU again, so the increase between two samples covers whole waits. */
std::int64_t runQueueWaitNs (long tid)
{
    std::ifstream file ("/proc/self/task/" + std::to_string (tid) + "/schedstat");
    std::int64_t onCpu = 0;
    std::int64_t waiting = -1;
    file >> onCpu >> waiting;
    return file ? waiting : -1;
}

/** A real-time thread like a system audio device's callback thread (WASAPI, CoreAudio and ALSA run theirs at
    real-time priority): every millisecond it runs the CRASH_TRACERs of DeviceManager's audio callback. */
class EmulatedSystemAudioThread final : public juce::Thread
{
public:
    EmulatedSystemAudioThread()
        : juce::Thread ("T-113 audio callback")
    {
    }
    ~EmulatedSystemAudioThread() override { stopThread (2000); }

    void run() override
    {
        using tracktion::engine::CrashStackTracer;
        while (!threadShouldExit())
        {
            for (int i = 0; i < 20; ++i)
                CRASH_TRACER_PLUGIN ("T-113 emulated callback")
            callbacks.fetch_add (1, std::memory_order_relaxed);
            wait (1);
        }
    }

    std::atomic<std::int64_t> callbacks{0};
};

std::vector<std::string> realtimeThreadsOfThisProcess()
{
    std::vector<std::string> threads;
    for (const auto& task : juce::File ("/proc/self/task").findChildFiles (juce::File::findDirectories, false))
    {
        const auto policy = sched_getscheduler (task.getFileName().getIntValue());
        if (policy == SCHED_FIFO || policy == SCHED_RR)
            threads.push_back (task.getFileName().toStdString() + " " +
                               task.getChildFile ("comm").loadFileAsString().trim().toStdString());
    }
    return threads;
}
} // namespace
#endif

// Hidden ([.]): evidence for T-113 AC2 only, never run by ctest (see the file header).
TEST_CASE ("T-113 AC2 with real-time worker threads (desktop-app configuration) Edit load and destroy while playing "
           "never stall the message thread",
           "[.][stress][realtime]")
{
#if JUCE_LINUX
    // T-106's stall, in the desktop app's configuration: a system audio device (AudioDeviceMode::system, not headless,
    // so Tracktion's graph workers run at SCHED_RR 99) plus a real-time audio callback thread that runs CRASH_TRACERs,
    // and the message thread loads and destroys Edits (thousands of CRASH_TRACERs) while playing. Everything shares
    // one CPU, so any spin of a real-time thread on a lock a preempted message thread holds is a stall until the
    // kernel's RT throttling (~950 ms). A monitor thread on another CPU samples the message thread's run-queue wait.
    // The system device type does not exist, so the host falls back to the null device (as the desktop app does
    // without an output) and the test never touches audio hardware; the emulated callback thread stands in for the
    // device's real-time thread.
    const ScopedSingleCpu singleCpu;
    REQUIRE (singleCpu.pinned());
    cpu_set_t monitorCpus = singleCpu.originalCpus();
    for (std::size_t cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        if (CPU_ISSET (cpu, &monitorCpus))
        {
            CPU_CLR (cpu, &monitorCpus); // the pinned CPU
            break;
        }
    if (CPU_COUNT (&monitorCpus) == 0)
        SKIP ("needs a second CPU for the monitor thread");

    const auto messageThreadId = static_cast<long> (syscall (SYS_gettid));
    REQUIRE (runQueueWaitNs (messageThreadId) >= 0);

    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    const vibe::test::TempDir projects;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = vibe::AudioDeviceMode::system;
    options.systemDeviceType = "No Such Audio Driver";
    vibe::EngineHost host (options);
    REQUIRE_FALSE (host.isHeadless());
    REQUIRE (host.nullAudioDevice() != nullptr);
    // Tracktion's default: one graph worker per further CPU (all CPUs of the machine, not the affinity mask).
    CHECK (host.engine().getEngineBehaviour().getNumberOfCPUsToUseForAudio() == juce::SystemStats::getNumCpus());

    EmulatedSystemAudioThread audioThread;
    const auto realtimeGranted = audioThread.startRealtimeThread (juce::Thread::RealtimeOptions{}.withPriority (8));
    if (!realtimeGranted)
    {
        WARN ("real-time scheduling is not permitted here (no CAP_SYS_NICE / RLIMIT_RTPRIO): the stall this test "
              "guards against cannot happen, so it is not detected either");
        REQUIRE (audioThread.startThread());
    }

    vibe::commands::CommandDispatcher dispatcher{host.engine()};
    REQUIRE (dispatcher.dispatch ("project.new", {{"tempoBpm", 120.0}}).ok());
    for (int i = 0; i < 4; ++i)
    {
        const auto track = dispatcher.dispatch ("track.create", {{"kind", "midi"}, {"name", "Synth"}});
        REQUIRE (track.ok());
        const auto trackId = track.value().at ("track").at ("id");
        REQUIRE (dispatcher.dispatch ("device.addInstrument", {{"trackId", trackId}, {"pluginId", "synth"}}).ok());
        REQUIRE (dispatcher.dispatch ("device.addEffect", {{"trackId", trackId}, {"pluginId", "eq"}}).ok());
        const auto clip =
            dispatcher.dispatch ("clip.createMidi", {{"trackId", trackId}, {"start", 0.0}, {"length", 32.0}});
        REQUIRE (clip.ok());
        nlohmann::json notes = nlohmann::json::array();
        for (int n = 0; n < 64; ++n)
            notes.push_back ({{"pitch", 48 + (n * 7 + i) % 36}, {"start", n * 0.5}, {"length", 0.5}});
        REQUIRE (
            dispatcher.dispatch ("notes.add", {{"clipId", clip.value().at ("clip").at ("id")}, {"notes", notes}}).ok());
    }
    const auto projectPath = projects.file ("t113.vibe").getFullPathName().toStdString();
    REQUIRE (dispatcher.dispatch ("project.save", {{"path", projectPath}}).ok());
    REQUIRE (dispatcher.dispatch ("transport.play", nlohmann::json::object()).ok());
    vibe::test::pumpMessageLoop (300);

    const auto realtimeThreads = realtimeThreadsOfThisProcess();
    for (const auto& thread : realtimeThreads)
        UNSCOPED_INFO ("real-time thread: " << thread);
    if (realtimeGranted)
        CHECK (realtimeThreads.size() >= 2); // the emulated callback and at least one graph worker

    using Clock = std::chrono::steady_clock;
    std::atomic<bool> monitoring{true};
    std::atomic<std::int64_t> longestWaitNs{0};
    std::thread monitor (
        [&]
        {
            sched_setaffinity (0, sizeof (monitorCpus), &monitorCpus);
            auto last = runQueueWaitNs (messageThreadId);
            while (monitoring.load())
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
                const auto now = runQueueWaitNs (messageThreadId);
                if (now >= 0 && last >= 0)
                    longestWaitNs = std::max (longestWaitNs.load(), now - last);
                last = now;
            }
        });

    const auto started = Clock::now();
    const auto callbacksBefore = audioThread.callbacks.load();
    const auto nullBlocksBefore = host.nullAudioDevice()->getCallbackCount();
    int loads = 0;
    bool allOk = true;
    while (Clock::now() - started < std::chrono::seconds (3))
    {
        // Load a new Edit and destroy the playing one, then play the new one.
        allOk = allOk && dispatcher.dispatch ("project.open", {{"path", projectPath}}).ok();
        allOk = allOk && dispatcher.dispatch ("transport.play", nlohmann::json::object()).ok();
        ++loads;
        // Between loads the message thread keeps taking CRASH_TRACERs (as T-106's reproduction did).
        const auto burstEnd = Clock::now() + std::chrono::milliseconds (50);
        while (Clock::now() < burstEnd)
            for (int i = 0; i < 100; ++i)
                const tracktion::engine::CrashStackTracer tracer (__FILE__, __FUNCTION__, __LINE__, nullptr);
        vibe::test::pumpMessageLoop (10);
    }
    monitoring = false;
    monitor.join();
    REQUIRE (dispatcher.dispatch ("transport.stop", nlohmann::json::object()).ok());
    audioThread.stopThread (2000);

    const auto longestWaitMs = static_cast<double> (longestWaitNs.load()) / 1.0e6;
    std::cout << "T-113 AC2 measurement: one CPU, real-time " << (realtimeGranted ? "granted" : "NOT granted") << ", "
              << realtimeThreads.size() << " real-time threads, " << loads << " Edit loads, longest message-thread "
              << "run-queue wait " << longestWaitMs << " ms, emulated callbacks "
              << (audioThread.callbacks.load() - callbacksBefore) << ", null device blocks "
              << (host.nullAudioDevice()->getCallbackCount() - nullBlocksBefore) << std::endl;
    CHECK (allOk);
    CHECK (loads >= 3);
    // The stall was ~950 ms (RT throttling). A remaining rare stall here comes from other Tracktion spin waits
    // (vcaTrackLock, T-111, post-MVP), not from CRASH_TRACER; T-113's report shows the stacks.
    CHECK (longestWaitMs < 50.0);
#else
    SKIP ("Linux only: needs sched_setaffinity, SCHED_RR semantics and /proc schedstat");
#endif
}
