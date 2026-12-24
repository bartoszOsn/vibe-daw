#include "vibe/model/StretchedAudio.h"

#include "vibe/Paths.h"
#include "vibe/model/AudioFiles.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace vibe::model
{
namespace
{
/** Identifies the content of the source and the stretch. */
std::string keyOf (const StretchRequest& request)
{
    const auto& file = request.source;
    // Files of the audio store are named after their content (ADR-037); others are checked like in the peak cache.
    auto identity = file.getFileName();
    if (!isStoreFileName (identity))
        identity = file.getFullPathName() + "|" + juce::String (file.getSize()) + "|" +
                   juce::String (file.getLastModificationTime().toMilliseconds());

    char ratio[64];
    std::snprintf (ratio, sizeof (ratio), "|%.12g", request.timeRatio);
    return identity.toStdString() + ratio;
}

int workerCount()
{
    // Stretching must leave room for the audio thread and the user interface.
    return std::clamp (juce::SystemStats::getNumCpus() / 2, 1, 2);
}
} // namespace

class StretchedAudioCache::Worker final : public juce::Thread
{
public:
    explicit Worker (StretchedAudioCache& cacheToServe)
        : juce::Thread ("Vibe time stretch")
        , cache (cacheToServe)
    {
        startThread (juce::Thread::Priority::low);
    }

    ~Worker() override { stopThread (-1); } // the cache has told nextJob() to stop

    void run() override
    {
        while (const auto job = cache.nextJob())
        {
            job->result = audio::stretchAudioFile (job->source, job->destination, job->timeRatio, job->cancel);
            if (job->cancel.load())
                job->destination.deleteFile(); // cancelled just after it was finished
            job->finished.store (true, std::memory_order_release);
            cache.triggerAsyncUpdate();
        }
    }

private:
    StretchedAudioCache& cache;
};

//======================================================================================================================
StretchedAudioCache::User::User (StretchedAudioCache& cache)
    : owner (cache)
{
    JUCE_ASSERT_MESSAGE_THREAD
    owner.users.push_back (this);
}

StretchedAudioCache::User::~User()
{
    JUCE_ASSERT_MESSAGE_THREAD
    std::erase (owner.users, this);
    owner.update();
}

void StretchedAudioCache::User::setWanted (const std::vector<StretchRequest>& requests)
{
    JUCE_ASSERT_MESSAGE_THREAD
    wanted = requests;
    owner.update();
}

std::string StretchedAudioCache::User::waitUntilReady()
{
    JUCE_ASSERT_MESSAGE_THREAD

    for (const auto& request : wanted)
        if (const auto found = owner.entries.find (keyOf (request));
            found != owner.entries.end() && !found->second.error.empty())
            owner.entries.erase (found);
    owner.update();

    const auto requests = wanted; // the message loop may change the set
    for (const auto& request : requests)
        for (;;)
        {
            owner.collect();
            const auto found = owner.entries.find (keyOf (request));
            if (found == owner.entries.end())
                return "The stretched audio is not needed any more";
            if (found->second.job == nullptr)
            {
                if (!found->second.error.empty())
                    return found->second.error;
                break;
            }
            juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
        }
    return {};
}

//======================================================================================================================
StretchedAudioCache::StretchedAudioCache (tracktion::Engine& engineToUse, std::int64_t maxUnwantedBytes)
    : engine (engineToUse)
    , byteBudget (maxUnwantedBytes)
    , folder (vibe::temporaryDirectory().getChildFile ("vibe-stretched-" + juce::Uuid().toString()))
{
}

StretchedAudioCache::~StretchedAudioCache()
{
    JUCE_ASSERT_MESSAGE_THREAD
    jassert (users.empty());
    for (auto& [key, entry] : entries)
        if (entry.job != nullptr)
            entry.job->cancel = true;
    {
        const std::lock_guard lock (queueLock);
        stopping = true;
    }
    queueChanged.notify_all();
    workers.clear(); // waits for them
    cancelPendingUpdate();

    for (const auto& [key, entry] : entries)
        if (entry.file != juce::File())
            engine.getAudioFileManager().releaseFile (tracktion::AudioFile (engine, entry.file));
    // Only ever our own private folder (a fresh UUID name).
    if (folder.isDirectory())
        folder.deleteRecursively();
}

std::optional<juce::File> StretchedAudioCache::find (const StretchRequest& request)
{
    JUCE_ASSERT_MESSAGE_THREAD
    collect();
    const auto found = entries.find (keyOf (request));
    if (found == entries.end() || !found->second.isReady())
        return std::nullopt;
    found->second.lastUse = ++useCounter;
    return found->second.file;
}

int StretchedAudioCache::readyCount() const
{
    return static_cast<int> (
        std::count_if (entries.begin(), entries.end(), [] (const auto& entry) { return entry.second.isReady(); }));
}

void StretchedAudioCache::handleAsyncUpdate()
{
    collect();
    // A user may go away or change its set in the callback.
    const auto toNotify = users;
    for (auto* user : toNotify)
        if (std::find (users.begin(), users.end(), user) != users.end() && !user->wanted.empty())
            user->stretchedAudioReady();
}

void StretchedAudioCache::collect()
{
    for (auto& [key, entry] : entries)
    {
        if (entry.job == nullptr || !entry.job->finished.load (std::memory_order_acquire))
            continue;
        const auto job = std::exchange (entry.job, nullptr);
        entry.lastUse = ++useCounter;
        if (job->result.ok)
        {
            entry.bytes = entry.file.getSize();
            ++completed;
        }
        else
        {
            entry.error = job->result.error.empty() ? "The stretch was cancelled" : job->result.error;
            juce::Logger::writeToLog ("Vibe DAW: stretching " + job->source.getFullPathName() +
                                      " failed: " + juce::String (entry.error));
        }
    }
}

std::map<std::string, StretchRequest> StretchedAudioCache::allWanted() const
{
    std::map<std::string, StretchRequest> result;
    for (const auto* user : users)
        for (const auto& request : user->wanted)
            result.emplace (keyOf (request), request);
    return result;
}

void StretchedAudioCache::update()
{
    collect();
    const auto wanted = allWanted();

    // Unwanted work is cancelled first, so the workers are free for the new.
    std::int64_t unwantedBytes = 0;
    for (auto it = entries.begin(); it != entries.end();)
    {
        const auto& entry = it->second;
        if (wanted.count (it->first) > 0)
        {
            ++it;
            continue;
        }
        if (entry.isReady())
        {
            unwantedBytes += entry.bytes;
            ++it;
            continue;
        }
        if (entry.job != nullptr)
        {
            entry.job->cancel = true;
            const std::lock_guard lock (queueLock);
            std::erase (queue, entry.job);
        }
        it = entries.erase (it);
    }

    while (unwantedBytes > byteBudget)
    {
        auto oldest = entries.end();
        for (auto it = entries.begin(); it != entries.end(); ++it)
            if (it->second.isReady() && wanted.count (it->first) == 0 &&
                (oldest == entries.end() || it->second.lastUse < oldest->second.lastUse))
                oldest = it;
        if (oldest == entries.end() || !deleteFile (oldest->second))
            break; // tried again at the next change
        unwantedBytes -= oldest->second.bytes;
        entries.erase (oldest);
    }

    for (const auto& [key, request] : wanted)
        if (entries.count (key) == 0)
            start (key, request);
}

void StretchedAudioCache::start (const std::string& key, const StretchRequest& request)
{
    auto& entry = entries[key];
    if (!folder.isDirectory() && folder.createDirectory().failed())
    {
        entry.error = "Cannot create the folder " + folder.getFullPathName().toStdString();
        return;
    }

    // Never the same name twice: Tracktion caches information about files by their path.
    entry.file = folder.getChildFile (juce::String (++fileCounter) + ".wav");
    entry.job = std::make_shared<Job>();
    entry.job->source = request.source;
    entry.job->destination = entry.file;
    entry.job->timeRatio = request.timeRatio;
    {
        const std::lock_guard lock (queueLock);
        queue.push_back (entry.job);
    }
    if (workers.empty()) // engines without warped clips have no threads
        for (int i = 0; i < workerCount(); ++i)
            workers.push_back (std::make_unique<Worker> (*this));
    queueChanged.notify_one();
}

bool StretchedAudioCache::deleteFile (const Entry& entry)
{
    engine.getAudioFileManager().releaseFile (tracktion::AudioFile (engine, entry.file));
    return entry.file.deleteFile();
}

std::shared_ptr<StretchedAudioCache::Job> StretchedAudioCache::nextJob()
{
    std::unique_lock lock (queueLock);
    queueChanged.wait (lock, [this] { return stopping || !queue.empty(); });
    if (stopping)
        return nullptr;
    auto job = std::move (queue.front());
    queue.pop_front();
    return job;
}
} // namespace vibe::model
