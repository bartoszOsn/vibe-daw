// EngineHost shutdown: Tracktion's background job threads are stopped before the engine is destroyed.
// Regression for the Windows CI abort "JUCE Assertion failure in threads/juce_Thread.cpp:265" right after
// "Cleaning up temp files..": juce::ThreadPool's destructor (tracktion::BackgroundJobManager) gives each idle
// pool thread only 500 ms to exit and kills it otherwise. EngineHost now stops those threads itself and
// waits for them without that limit.
//
// T-097: the same abort came back on Windows CI from JUCE's "thumb cache" thread (juce::AudioThumbnailCache, owned by
// tracktion::AudioFileManager, low priority): ~TimeSliceThread gives it only 2 s to exit. EngineHost now stops it
// itself too, without that limit.
//
// T-098: Tracktion's "Preview Buffer" (AudioFileCache) and "Audio file decompressing" (BufferedAudioFileManager)
// TimeSliceThreads have the same 2 s kill. Both start when a FLAC clip plays; EngineHost stops them too.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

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
double nowMs()
{
    return juce::Time::getMillisecondCounterHiRes();
}

/** A time slice client whose first time slice blocks its juce::TimeSliceThread, ignoring stop requests, until
    `holdMs` after the moment the test starts tearing the engine down (`teardownStartedAt`): a thread that cannot run
    (and so cannot exit) for that long, as when it is starved of CPU. Measured from the start of the teardown, so
    the thread is still busy when ~TimeSliceThread's 2000 ms wait ends, however slow the machine is (T-098 part 3).
    If the teardown never starts (a failed REQUIRE), it gives up 60 s after it entered, so the test cannot hang. */
class BusyTimeSliceClient final : public juce::TimeSliceClient
{
public:
    BusyTimeSliceClient (const std::atomic<double>& teardownStart, double holdMilliseconds)
        : teardownStartedAt (teardownStart)
        , holdMs (holdMilliseconds)
    {
    }

    int useTimeSlice() override
    {
        const auto enteredAt = nowMs();
        entered.store (true);

        for (;;)
        {
            const auto start = teardownStartedAt.load();
            const auto now = nowMs();
            if ((start > 0.0 && now >= start + holdMs) || now >= enteredAt + 60000.0)
                break;
            juce::Thread::sleep (5);
        }

        finishedAt.store (nowMs());
        return -1; // done: the thread removes this client
    }

    /** Adds the client to `thread` and waits (up to 5 s) until the thread is inside its time slice. */
    [[nodiscard]] bool blockThread (juce::TimeSliceThread& thread)
    {
        thread.addTimeSliceClient (this);
        for (int i = 0; i < 2500 && !entered.load(); ++i)
            juce::Thread::sleep (2);
        return entered.load();
    }

    std::atomic<bool> entered{false};
    std::atomic<double> finishedAt{0.0};

private:
    const std::atomic<double>& teardownStartedAt;
    const double holdMs;
};

/** ~TimeSliceThread waits 2000 ms; the busy clients stay busy clearly longer than that from the start of the
    teardown. */
constexpr double busyAfterTeardownMs = 2600.0;
} // namespace

TEST_CASE ("T-097 AC3 the engine is torn down while the thumbnail cache thread is busy for longer than JUCE waits",
           "[engine][shutdown]")
{
    std::atomic<double> teardownStartedAt{0.0};
    BusyTimeSliceClient client{teardownStartedAt, busyAfterTeardownMs};

    std::optional<vibe::test::TestEngine> testEngine;
    testEngine.emplace();
    auto& thread = testEngine->engine().getAudioFileManager().getAudioThumbnailCache().getTimeSliceThread();
    REQUIRE (thread.isThreadRunning());
    REQUIRE (client.blockThread (thread));

    // Without EngineHost stopping the thread itself, this kills the busy thread: JUCE assertion, test aborted.
    teardownStartedAt.store (nowMs());
    testEngine.reset();
    const auto destroyedAt = nowMs();

    // The thread was still busy 2600 ms after the teardown started (longer than JUCE's 2000 ms), and the engine
    // waited for it to leave its time slice instead of killing it.
    CHECK (client.finishedAt.load() >= teardownStartedAt.load() + busyAfterTeardownMs);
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

namespace
{
nlohmann::json call (vibe::commands::CommandDispatcher& dispatcher, std::string_view method,
                     const nlohmann::json& params = nlohmann::json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

bool waitFor (const std::function<bool()>& condition, int timeoutMilliseconds = 5000)
{
    for (int waited = 0; waited < timeoutMilliseconds && !condition(); waited += 20)
        pumpMessageLoop (20);
    return condition();
}
} // namespace

TEST_CASE ("T-098 AC2 a FLAC clip plays and the engine is torn down while its reader threads are busy",
           "[engine][shutdown][realtime]")
{
    std::atomic<double> teardownStartedAt{0.0};
    BusyTimeSliceClient previewClient{teardownStartedAt, busyAfterTeardownMs};
    BusyTimeSliceClient decompressingClient{teardownStartedAt, busyAfterTeardownMs};

    std::optional<vibe::test::TestEngine> testEngine;
    testEngine.emplace (vibe::AudioDeviceMode::nullRealtime);
    auto& host = testEngine->engineHost();
    REQUIRE (host.audioDeviceError().empty());
    auto& previewThread = host.previewBufferThread();
    auto& decompressingThread = host.audioFileDecompressingThread();

    std::optional<vibe::commands::CommandDispatcher> dispatcher;
    dispatcher.emplace (host.engine());
    call (*dispatcher, "project.new");
    const auto track = call (*dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");

    // A 4 s stereo FLAC file (Tracktion decodes non-WAV/AIFF files through its buffered readers).
    juce::FlacAudioFormat flac;
    const auto file = testEngine->tempDir().file ("loop.flac");
    REQUIRE (vibe::test::writeAudioFile (flac, file, vibe::test::sineBuffer (4.0, 220.0, 48000.0, 2), 48000.0));
    call (*dispatcher, "clip.importAudio",
          {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0}});
    pumpMessageLoop();

    // Before playback neither thread runs; playing the FLAC clip starts both.
    CHECK_FALSE (previewThread.isThreadRunning());
    CHECK_FALSE (decompressingThread.isThreadRunning());
    REQUIRE (call (*dispatcher, "transport.play").at ("playing") == true);
    REQUIRE (waitFor ([&] { return previewThread.isThreadRunning() && decompressingThread.isThreadRunning(); }));
    pumpMessageLoop (300);

    // Both threads are now stuck in a time slice past the point where ~TimeSliceThread would kill them.
    REQUIRE (previewClient.blockThread (previewThread));
    REQUIRE (decompressingClient.blockThread (decompressingThread));

    // Without EngineHost stopping these threads itself, the engine's destructor kills them: JUCE assertion
    // (juce_Thread.cpp), test aborted.
    teardownStartedAt.store (nowMs());
    dispatcher.reset(); // the Edit first, as the engine requires
    testEngine.reset();
    const auto destroyedAt = nowMs();

    for (const auto* client : {&previewClient, &decompressingClient})
    {
        CHECK (client->finishedAt.load() >= teardownStartedAt.load() + busyAfterTeardownMs);
        CHECK (client->finishedAt.load() <= destroyedAt);
    }
}

TEST_CASE ("T-098 EngineHost stops the audio file reader threads before the engine is destroyed", "[engine][shutdown]")
{
    vibe::test::TestEngine testEngine;
    auto& host = testEngine.engineHost();
    auto& previewThread = host.previewBufferThread();
    auto& decompressingThread = host.audioFileDecompressingThread();

    // Nothing to stop: returns at once.
    CHECK (host.stopAudioFileReaderThreads());

    previewThread.startThread (juce::Thread::Priority::low);
    decompressingThread.startThread (juce::Thread::Priority::normal);
    REQUIRE (previewThread.isThreadRunning());
    REQUIRE (decompressingThread.isThreadRunning());

    CHECK (host.stopAudioFileReaderThreads());
    CHECK_FALSE (previewThread.isThreadRunning());
    CHECK_FALSE (decompressingThread.isThreadRunning());

    // A second call (the destructor's) has nothing left to stop.
    CHECK (host.stopAudioFileReaderThreads());
}
