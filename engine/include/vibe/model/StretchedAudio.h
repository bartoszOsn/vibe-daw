#pragma once

#include "vibe/audio/TimeStretch.h"
#include "vibe/model/WarpMarkers.h"

#include <tracktion_engine/tracktion_engine.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
/** Where each moment of a file is heard (T-134), with its hash: maps can have thousands of points and are compared and
    looked up often. Shared by the requests of all clips with the same markers. */
struct StretchMap
{
    explicit StretchMap (std::vector<audio::TimeMapPoint> pointsToUse);

    const std::vector<audio::TimeMapPoint> points; ///< see audio::StretchSettings::map
    const std::string hash;                        ///< 128 bits of the points
};

/** A stretched copy of an audio file: `source` made `timeRatio` times as long and `semitones` higher. */
struct StretchRequest
{
    juce::File source;
    double timeRatio = 1.0;
    double semitones = 0.0;                     ///< T-133
    std::shared_ptr<const StretchMap> map = {}; ///< T-134: replaces timeRatio; nullptr: the same ratio everywhere
    bool operator== (const StretchRequest& other) const
    {
        return source == other.source && juce::exactlyEqual (timeRatio, other.timeRatio) &&
               juce::exactlyEqual (semitones, other.semitones) &&
               (map == other.map || (map != nullptr && other.map != nullptr && map->hash == other.map->hash));
    }
};

/** Whether the stretched copy of a request exists. */
struct StretchStatus
{
    enum class State
    {
        ready,
        stretching, ///< queued or running
        failed,
    };
    State state = State::stretching;
    std::string error; ///< why it failed
};

/** Outcome of waiting for stretched copies. */
struct StretchWait
{
    std::string error; ///< empty: every copy is ready
    /** Set if the copies are fine but would take longer than the wait limit: about how much longer. */
    std::optional<double> secondsLeft;
};

/**
    The engine's stretched copies of audio files (T-132, docs/decisions/T-132.md). Warped clips and clips with another
    pitch (T-133) play these files.

    Users of copies (one per open project, plus offline renders) register the complete set they need with setWanted();
    missing copies are made on low priority worker threads and stretchedAudioChanged() is called when one is finished
   or failed. Work nobody wants any more is cancelled. Finished copies stay for later (undo, tempo back and forth) until
   the unwanted ones exceed the byte budget; then the least recently used are deleted, but only some time after they
   became unwanted, because playback reads them until its graph has been rebuilt.

    A failed copy is tried again with retry(), by waitUntilReady(), and by itself once there is more disk space if it
   could not be written.

    The files are private, in the system's temp folder, and are deleted with this object: they can always be made again,
    so they are neither project state nor saved. A copy of a file in a project's audio store is identified by the
   content hash in its name, so it stays valid when the project is saved somewhere else. The folder of a running
   engine is protected by a juce::InterProcessLock with the folder's name; the constructor deletes the folders of
   engines that crashed (vibe::runWithAbandonedLock).

    Owned by the EngineHost. Message thread only.
*/
class StretchedAudioCache final : private juce::AsyncUpdater, private juce::Timer
{
public:
    static constexpr std::int64_t defaultMaxUnwantedBytes = std::int64_t{2} * 1024 * 1024 * 1024;
    /** A render fails instead of waiting longer than this, wherever it waits (RPC queue or command). Well below the MCP
     * server's request timeout (55 s). */
    static constexpr double defaultWaitLimitSeconds = 30.0;

    explicit StretchedAudioCache (tracktion::Engine& engine, std::int64_t maxUnwantedBytes = defaultMaxUnwantedBytes);
    ~StretchedAudioCache() override;

    StretchedAudioCache (const StretchedAudioCache&) = delete;
    StretchedAudioCache& operator= (const StretchedAudioCache&) = delete;

    /** Registers with a cache while it exists. */
    class User
    {
    public:
        explicit User (StretchedAudioCache& cache);
        virtual ~User();
        User (const User&) = delete;
        User& operator= (const User&) = delete;

        /** Replaces the set of copies this user needs. */
        void setWanted (const std::vector<StretchRequest>& requests);
        /** Blocks until every wanted copy is finished, running the message loop meanwhile. Copies that failed before
            are tried again. Gives up at once if that would take longer than the wait limit, when the limit is over, and
            when the message loop quits. During a ScopedNoWaiting it only looks: it neither waits nor tries again. */
        [[nodiscard]] StretchWait waitUntilReady();

    protected:
        /** Copies were finished, failed or are tried again (message thread, from the message loop). */
        virtual void stretchedAudioChanged() {}

    private:
        friend class StretchedAudioCache;
        StretchedAudioCache& owner;
        std::vector<StretchRequest> wanted;
    };

    /** The finished copy, or nullopt if it does not exist (yet). */
    [[nodiscard]] std::optional<juce::File> find (const StretchRequest& request);

    /** Of a wanted copy; `stretching` if the copy is not known (yet). */
    [[nodiscard]] StretchStatus status (const StretchRequest& request);

    /** Starts a failed copy again; false if it did not fail. */
    bool retry (const StretchRequest& request);

    /** About how long until all of these wanted copies are finished; 0 if none is being made. From the speed of the
        stretches so far. */
    [[nodiscard]] double secondsUntilReady (const std::vector<StretchRequest>& requests);

    [[nodiscard]] double waitLimitSeconds() const noexcept { return waitLimit; }
    void setWaitLimitSeconds (double seconds) noexcept { waitLimit = seconds; }

    /** While it exists, waitUntilReady() never blocks. For callers that did the waiting before (the RPC server, in its
        queue), so that a second wait never holds up everybody. */
    class ScopedNoWaiting
    {
    public:
        explicit ScopedNoWaiting (StretchedAudioCache* cacheToUse) noexcept
            : cache (cacheToUse)
            , previous (cache != nullptr && cache->mayWait)
        {
            if (cache != nullptr)
                cache->mayWait = false;
        }
        ~ScopedNoWaiting()
        {
            if (cache != nullptr)
                cache->mayWait = previous;
        }
        ScopedNoWaiting (const ScopedNoWaiting&) = delete;
        ScopedNoWaiting& operator= (const ScopedNoWaiting&) = delete;

    private:
        StretchedAudioCache* cache;
        bool previous;
    };

    using StretchFunction = std::function<audio::StretchResult (
        const juce::File& source, const juce::File& destination, const audio::StretchSettings& settings,
        const std::atomic<bool>& cancel, std::atomic<std::int64_t>& samplesDone)>;
    /** Tests only: replacements for the stretching (called on worker threads) and for the free disk space. */
    struct TestHooks
    {
        StretchFunction stretch;
        std::function<std::int64_t()> bytesFree;
    };
    void setHooksForTests (TestHooks newHooks) { hooks = std::move (newHooks); }

    [[nodiscard]] WarpContentCache& warpContents() noexcept { return contents; }

    /** Number of stretches finished successfully so far (for tests). */
    [[nodiscard]] int completedCount() const noexcept { return completed; }
    /** Number of finished copies on disk (for tests). */
    [[nodiscard]] int readyCount() const;

private:
    /** Shared with a worker thread. */
    struct Job
    {
        juce::File source, destination;
        audio::StretchSettings settings;
        StretchFunction stretch;
        std::int64_t sourceSamples = 0;
        double work = 0.0; ///< samples of all channels, of the source or the copy (the longer one)
        std::atomic<bool> cancel{false};
        std::atomic<bool> finished{false};
        std::atomic<double> startedAt{0.0}; ///< juce::Time::getMillisecondCounterHiRes(); 0 = queued
        std::atomic<std::int64_t> samplesDone{0};
        audio::StretchResult result; ///< valid once `finished`
    };

    struct Entry
    {
        std::shared_ptr<Job> job; ///< until its result was collected
        juce::File file;
        std::int64_t bytes = 0;
        std::uint64_t lastUse = 0;
        double unwantedSince = 0.0; ///< juce::Time::getMillisecondCounterHiRes(); 0 = wanted
        std::string error;          ///< not empty: the stretch failed
        bool writeFailed = false;   ///< it failed because the copy could not be written
        std::int64_t bytesNeeded = 0, bytesFreeAtFailure = 0;

        [[nodiscard]] bool isReady() const { return job == nullptr && error.empty(); }
    };

    class Worker;

    void handleAsyncUpdate() override;
    /** Upkeep, only while needsUpkeep(). */
    void timerCallback() override;
    [[nodiscard]] bool needsUpkeep() const;
    void scheduleUpkeep();
    void notifyUsers();
    /** Takes over the results of finished jobs. */
    void collect();
    /** Starts missing copies and cancels unwanted work. */
    void update();
    [[nodiscard]] std::int64_t unwantedBytes() const;
    /** Deletes old copies while the unwanted ones exceed the budget. */
    void deleteOldCopies();
    /** Tries copies again that could not be written, if there is more disk space now. */
    bool retryAfterDiskChange();
    [[nodiscard]] std::int64_t bytesFree() const;
    /** Of a job that is not finished. */
    [[nodiscard]] double secondsLeft (const Job& job) const;
    [[nodiscard]] std::map<std::string, StretchRequest> allWanted() const;
    void start (const std::string& key, const StretchRequest& request);
    /** Deletes a finished copy; false if the system refuses (a file still open on Windows). */
    bool deleteFile (const Entry& entry);

    [[nodiscard]] std::shared_ptr<Job> nextJob(); ///< worker threads: waits; nullptr = stop

    tracktion::Engine& engine;
    const std::int64_t byteBudget;
    const juce::File folder;
    std::unique_ptr<juce::InterProcessLock> folderLock; ///< held while the folder exists
    double waitLimit = defaultWaitLimitSeconds;
    bool mayWait = true;     ///< see ScopedNoWaiting
    double samplesPerSecond; ///< of one worker, all channels counted
    TestHooks hooks;
    std::vector<User*> users;
    std::map<std::string, Entry> entries;
    WarpContentCache contents; ///< T-134
    std::uint64_t useCounter = 0;
    std::uint64_t fileCounter = 0;
    int completed = 0;

    std::mutex queueLock;
    std::condition_variable queueChanged;
    std::deque<std::shared_ptr<Job>> queue; // guarded by queueLock
    bool stopping = false;                  // guarded by queueLock
    std::vector<std::unique_ptr<Worker>> workers;
};
} // namespace vibe::model
