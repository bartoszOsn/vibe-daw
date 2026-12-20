// EngineHost shutdown: Tracktion's background job threads are stopped before the engine is destroyed.
// Regression for the Windows CI abort "JUCE Assertion failure in threads/juce_Thread.cpp:265" right after
// "Cleaning up temp files..": juce::ThreadPool's destructor (tracktion::BackgroundJobManager) gives each idle
// pool thread only 500 ms to exit and kills it otherwise. EngineHost now stops those threads itself and
// waits for them without that limit.
//
// T-097: the same abort came back on Windows CI from JUCE's "thumb cache" thread (juce::AudioThumbnailCache, owned by
// tracktion::AudioFileManager, low priority): ~TimeSliceThread gives it only 2 s to exit. EngineHost now stops it
// itself too, without that limit.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>
#include <optional>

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

namespace
{
/** A thumbnail cache client whose first time slice blocks the thread, ignoring stop requests, for `busyMs`: a
    "thumb cache" thread that cannot run (and so cannot exit) for that long, as when it is starved of CPU. */
class BusyTimeSliceClient final : public juce::TimeSliceClient
{
public:
    explicit BusyTimeSliceClient (int busyMilliseconds)
        : busyMs (busyMilliseconds)
    {
    }

    int useTimeSlice() override
    {
        entered.store (true);
        juce::Thread::sleep (busyMs);
        finishedAt.store (juce::Time::getMillisecondCounterHiRes());
        return -1; // done: the thread removes this client
    }

    std::atomic<bool> entered{false};
    std::atomic<double> finishedAt{0.0};

private:
    const int busyMs;
};
} // namespace

TEST_CASE ("T-097 AC3 the engine is torn down while the thumbnail cache thread is busy for longer than JUCE waits",
           "[engine][shutdown]")
{
    // ~TimeSliceThread waits 2000 ms; stay busy clearly longer than that from the moment teardown starts.
    constexpr int busyMs = 2600;
    BusyTimeSliceClient client{busyMs};

    std::optional<vibe::test::TestEngine> testEngine;
    testEngine.emplace();
    auto& thread = testEngine->engine().getAudioFileManager().getAudioThumbnailCache().getTimeSliceThread();
    REQUIRE (thread.isThreadRunning());

    thread.addTimeSliceClient (&client);
    for (int i = 0; i < 500 && !client.entered.load(); ++i)
        juce::Thread::sleep (2);
    REQUIRE (client.entered.load());

    // Without EngineHost stopping the thread itself, this kills the busy thread: JUCE assertion, test aborted.
    testEngine.reset();
    const auto destroyedAt = juce::Time::getMillisecondCounterHiRes();

    // The engine waited for the thread to leave its time slice instead of killing it.
    CHECK (client.finishedAt.load() > 0.0);
    CHECK (client.finishedAt.load() <= destroyedAt);
}

TEST_CASE ("T-097 EngineHost stops the thumbnail cache thread before the engine is destroyed", "[engine][shutdown]")
{
    vibe::test::TestEngine testEngine;
    auto& thread = testEngine.engine().getAudioFileManager().getAudioThumbnailCache().getTimeSliceThread();
    REQUIRE (thread.isThreadRunning());

    CHECK (testEngine.engineHost().stopThumbnailCacheThread());
    CHECK_FALSE (thread.isThreadRunning());

    // A second call (the destructor's) has nothing left to stop.
    CHECK (testEngine.engineHost().stopThumbnailCacheThread());
}
