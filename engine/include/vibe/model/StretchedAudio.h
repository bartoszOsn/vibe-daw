#pragma once

#include "vibe/audio/TimeStretch.h"

#include <tracktion_engine/tracktion_engine.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
/** A stretched copy of an audio file: `source` made `timeRatio` times as long at the same pitch. */
struct StretchRequest
{
    juce::File source;
    double timeRatio = 1.0;
};

/**
    The engine's stretched copies of audio files (T-132, docs/decisions/T-132.md). Warped clips play these files.

    Users of copies (one per open project, plus offline renders) register the complete set they need with setWanted();
    missing copies are made on low priority worker threads and stretchedAudioReady() is called when one is finished.
   Work nobody wants any more is cancelled. Finished copies stay for later (undo, tempo back and forth) until the
   unwanted ones exceed the byte budget; then the least recently used are deleted.

    The files are private, in the system's temp folder, and are deleted with this object: they can always be made again,
    so they are neither project state nor saved. A copy of a file in a project's audio store is identified by the
   content hash in its name, so it stays valid when the project is saved somewhere else.

    Owned by the EngineHost. Message thread only.
*/
class StretchedAudioCache final : private juce::AsyncUpdater
{
public:
    static constexpr std::int64_t defaultMaxUnwantedBytes = std::int64_t{2} * 1024 * 1024 * 1024;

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
            are tried again. Returns why a copy could not be made, or an empty string. */
        [[nodiscard]] std::string waitUntilReady();

    protected:
        /** A copy this user wants was finished (message thread, from the message loop). */
        virtual void stretchedAudioReady() {}

    private:
        friend class StretchedAudioCache;
        StretchedAudioCache& owner;
        std::vector<StretchRequest> wanted;
    };

    /** The finished copy, or nullopt if it does not exist (yet). */
    [[nodiscard]] std::optional<juce::File> find (const StretchRequest& request);

    /** Number of stretches finished successfully so far (for tests). */
    [[nodiscard]] int completedCount() const noexcept { return completed; }
    /** Number of finished copies on disk (for tests). */
    [[nodiscard]] int readyCount() const;

private:
    /** Shared with a worker thread. */
    struct Job
    {
        juce::File source, destination;
        double timeRatio = 1.0;
        std::atomic<bool> cancel{false};
        std::atomic<bool> finished{false};
        audio::StretchResult result; ///< valid once `finished`
    };

    struct Entry
    {
        std::shared_ptr<Job> job; ///< until its result was collected
        juce::File file;
        std::int64_t bytes = 0;
        std::uint64_t lastUse = 0;
        std::string error; ///< not empty: the stretch failed

        [[nodiscard]] bool isReady() const { return job == nullptr && error.empty(); }
    };

    class Worker;

    void handleAsyncUpdate() override;
    /** Takes over the results of finished jobs. */
    void collect();
    /** Starts missing copies, cancels unwanted work and deletes old copies. */
    void update();
    [[nodiscard]] std::map<std::string, StretchRequest> allWanted() const;
    void start (const std::string& key, const StretchRequest& request);
    /** Deletes a finished copy; false if the system refuses (a file still open on Windows). */
    bool deleteFile (const Entry& entry);

    [[nodiscard]] std::shared_ptr<Job> nextJob(); ///< worker threads: waits; nullptr = stop

    tracktion::Engine& engine;
    const std::int64_t byteBudget;
    const juce::File folder;
    std::vector<User*> users;
    std::map<std::string, Entry> entries;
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
