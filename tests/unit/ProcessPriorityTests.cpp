// T-098 AC1: the real-time null audio device must not move the test process into another priority class.
// On Windows, juce::Thread::startRealtimeThread calls Process::setPriority (RealtimePriority), which switches the
// whole process to REALTIME_PRIORITY_CLASS for good; parallel ctest processes then starve each other's low-priority
// threads (T-097). The null device starts its thread at the highest normal priority on Windows instead.
// The priority class exists only on Windows: elsewhere this test is skipped (Catch2 SKIP, reported by ctest).

#include "support/TestEngine.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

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
    ScopedPriorityClassRestore() : originalClass_{GetPriorityClass (GetCurrentProcess())} {}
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
