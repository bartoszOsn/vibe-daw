// EngineHost shutdown: Tracktion's background job threads are stopped before the engine is destroyed.
// Regression for the Windows CI abort "JUCE Assertion failure in threads/juce_Thread.cpp:265" right after
// "Cleaning up temp files..": juce::ThreadPool's destructor (tracktion::BackgroundJobManager) gives each idle
// pool thread only 500 ms to exit and kills it otherwise. EngineHost now stops those threads itself and
// waits for them without that limit.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>

using vibe::test::pumpMessageLoop;

TEST_CASE ("T-017 EngineHost stops every background job thread before the engine is destroyed", "[engine][shutdown]")
{
    vibe::test::TestEngine testEngine;
    auto& pool = testEngine.engine().getBackgroundJobs().getPool();
    const auto numThreads = pool.getNumThreads();
    REQUIRE (numThreads > 0);

    // The pool runs jobs before the threads are stopped.
    auto ranBefore = std::make_shared<std::atomic<bool>> (false);
    pool.addJob ([ranBefore] { ranBefore->store (true); });
    for (int i = 0; i < 200 && !ranBefore->load(); ++i)
        juce::Thread::sleep (10);
    REQUIRE (ranBefore->load());

    CHECK (testEngine.engineHost().stopBackgroundJobThreads() == numThreads);

    // Every pool thread has exited: a new job is never picked up.
    auto ranAfter = std::make_shared<std::atomic<bool>> (false);
    pool.addJob ([ranAfter] { ranAfter->store (true); });
    juce::Thread::sleep (300);
    CHECK_FALSE (ranAfter->load());
    CHECK (pool.getNumJobs() == 1);
    pool.removeAllJobs (true, 0);

    // A second call (the destructor's) has nothing left to stop and returns at once.
    const auto start = juce::Time::getMillisecondCounterHiRes();
    CHECK (testEngine.engineHost().stopBackgroundJobThreads() == 0);
    CHECK (juce::Time::getMillisecondCounterHiRes() - start < 1000.0);
}

TEST_CASE ("T-017 EngineHost can be destroyed right after start-up and after a command (repeatedly)",
           "[engine][shutdown]")
{
    // Destroying the engine while its pool threads (and Tracktion's start-up MIDI rescan) may still be starting.
    for (int i = 0; i < 10; ++i)
    {
        vibe::test::TestEngine testEngine;
    }

    for (int i = 0; i < 10; ++i)
    {
        vibe::test::TestEngine testEngine;
        vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};
        REQUIRE (dispatcher.dispatch ("project.new", nlohmann::json::object()).ok());
        REQUIRE (dispatcher.dispatch ("track.create", {{"kind", "midi"}, {"name", "Keys"}}).ok());
        pumpMessageLoop (10);
    }

    // With the real-time null device: DeviceManager::initialise() and the start-up MIDI rescan (T-016).
    const juce::ScopedJuceInitialiser_GUI juceInit;
    for (int i = 0; i < 5; ++i)
    {
        vibe::test::TempDir settings;
        vibe::EngineHostOptions options;
        options.applicationName = "VibeDAWTests";
        options.settingsDirectory = settings.path();
        options.audioDevice = vibe::AudioDeviceMode::nullRealtime;
        vibe::EngineHost host (options);
        CHECK (host.audioDeviceError().empty());
    }

    SUCCEED ("no JUCE assertion while stopping threads");
}
