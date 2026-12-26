#include "vibe/model/StretchedAudio.h"

#include "vibe/Paths.h"
#include "vibe/model/AudioFiles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <utility>

#if JUCE_WINDOWS
#include <process.h>
#else
#include <unistd.h>
#endif

namespace vibe::model
{
namespace
{
/** Two FNV-1a hashes (64 bits each) of the points, rounded to a nanosecond. */
std::string hashOf (const std::vector<audio::TimeMapPoint>& map)
{
    std::uint64_t first = 14695981039346656037u, second = 1099511628211u;
    const auto add = [&] (double seconds)
    {
        const auto value = static_cast<std::uint64_t> (std::llround (seconds * 1.0e9));
        for (int shift = 0; shift < 64; shift += 8)
        {
            const auto byte = (value >> shift) & 0xFFu;
            first = (first ^ byte) * 1099511628211u;
            second = (second ^ (byte + 1u)) * 1099511628211u;
        }
    };
    for (const auto& point : map)
    {
        add (point.source);
        add (point.target);
    }
    char text[40];
    std::snprintf (text, sizeof (text), "|%016llx%016llx", static_cast<unsigned long long> (first),
                   static_cast<unsigned long long> (second));
    return text;
}

/** Identifies the content of the source and the stretch. */
std::string keyOf (const StretchRequest& request)
{
    char settings[64];
    std::snprintf (settings, sizeof (settings), "|%.12g|%.12g", request.map == nullptr ? request.timeRatio : 0.0,
                   request.semitones);
    return audioFileIdentity (request.source) + settings + (request.map == nullptr ? "" : request.map->hash);
}

int workerCount()
{
    // Stretching must leave room for the audio thread and the user interface.
    return std::clamp (juce::SystemStats::getNumCpus() / 2, 1, 2);
}

/** Speed assumed before the first stretch was measured: 7.5 times real time for 48 kHz stereo (measured: 7 to 10). */
constexpr double assumedSamplesPerSecond = 720000.0;
constexpr int upkeepIntervalMs = 1000;
/** Playback graphs are rebuilt within milliseconds after a copy was replaced. */
constexpr double keepUnwantedMs = 2000.0;

double nowMs()
{
    return juce::Time::getMillisecondCounterHiRes();
}

constexpr const char* folderPrefix = "vibe-stretched-";

/** The start of the names of this process's folders. */
juce::String ownFolderPrefix()
{
#if JUCE_WINDOWS
    const auto processId = _getpid();
#else
    const auto processId = getpid();
#endif
    return folderPrefix + juce::String (static_cast<juce::int64> (processId)) + "-";
}

/** Deletes the folders of engines that crashed. A running engine holds the lock named after its folder, from before the
    folder exists until after it is gone. Folders of this process are skipped by name: POSIX record locks belong to the
    process, so probing one would release it. */
void deleteStaleFolders()
{
    const auto own = ownFolderPrefix();
    for (const auto& folder : vibe::temporaryDirectory().findChildFiles (juce::File::findDirectories, false,
                                                                         juce::String (folderPrefix) + "*"))
    {
        const auto name = folder.getFileName();
        if (name.startsWith (own))
            continue;
        // False if the engine still runs, or if that cannot be told: then the folder stays.
        juce::ignoreUnused (vibe::runWithAbandonedLock (name, [&folder] { folder.deleteRecursively(); }));
    }
}
} // namespace

StretchMap::StretchMap (std::vector<audio::TimeMapPoint> pointsToUse)
    : points (std::move (pointsToUse))
    , hash (hashOf (points))
{
}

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
            job->startedAt = nowMs();
            // Nothing may leave the thread: it would end the process. Memory can run out on a very long file.
            try
            {
                job->result =
                    job->stretch (job->source, job->destination, job->settings, job->cancel, job->samplesDone);
            }
            catch (const std::exception& error)
            {
                job->result = {};
                job->result.error = std::string ("Stretching failed: ") + error.what();
            }
            catch (...)
            {
                job->result = {};
                job->result.error = "Stretching failed";
            }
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

StretchWait StretchedAudioCache::User::waitUntilReady()
{
    JUCE_ASSERT_MESSAGE_THREAD

    const auto requests = wanted; // the message loop may change the set
    if (owner.mayWait)
        for (const auto& request : requests)
            owner.retry (request);

    const auto start = nowMs();
    const auto limit = owner.mayWait ? owner.waitLimit : 0.0;
    if (const auto seconds = owner.secondsUntilReady (requests); seconds > limit)
        return {"The audio of warped clips is still being stretched", seconds};

    for (;;)
    {
        bool ready = true;
        for (const auto& request : requests)
        {
            const auto status = owner.status (request);
            if (status.state == StretchStatus::State::failed)
                return {status.error, std::nullopt};
            ready = ready && status.state == StretchStatus::State::ready;
        }
        if (ready)
            return {};
        if ((nowMs() - start) / 1000.0 > limit) // the estimate was too low
            return {"The audio of warped clips is still being stretched",
                    std::max (1.0, owner.secondsUntilReady (requests))};
        if (!juce::MessageManager::getInstance()->runDispatchLoopUntil (5))
            return {"The engine is shutting down", std::nullopt};
    }
}

//======================================================================================================================
StretchedAudioCache::StretchedAudioCache (tracktion::Engine& engineToUse, std::int64_t maxUnwantedBytes)
    : engine (engineToUse)
    , byteBudget (maxUnwantedBytes)
    , folder (vibe::temporaryDirectory().getChildFile (ownFolderPrefix() + juce::Uuid().toString()))
    , samplesPerSecond (assumedSamplesPerSecond)
{
    deleteStaleFolders();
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
    stopTimer();

    for (const auto& [key, entry] : entries)
        if (entry.file != juce::File())
            engine.getAudioFileManager().releaseFile (tracktion::AudioFile (engine, entry.file));
    // Only ever our own private folder (a fresh UUID name).
    if (folder.isDirectory())
        folder.deleteRecursively();
    if (folderLock != nullptr)
    {
        folderLock.reset();
        vibe::deleteLockFile (folder.getFileName());
    }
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

StretchStatus StretchedAudioCache::status (const StretchRequest& request)
{
    JUCE_ASSERT_MESSAGE_THREAD
    collect();
    const auto found = entries.find (keyOf (request));
    if (found == entries.end() || found->second.job != nullptr)
        return {};
    if (!found->second.error.empty())
        return {StretchStatus::State::failed, found->second.error};
    return {StretchStatus::State::ready, {}};
}

bool StretchedAudioCache::retry (const StretchRequest& request)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto found = entries.find (keyOf (request));
    if (found == entries.end() || found->second.error.empty())
        return false;
    entries.erase (found);
    update();
    return true;
}

double StretchedAudioCache::secondsLeft (const Job& job) const
{
    const auto startedAt = job.startedAt.load();
    if (startedAt <= 0.0 || job.sourceSamples <= 0)
        return job.work / samplesPerSecond;
    const auto done = std::min (1.0, static_cast<double> (job.samplesDone.load (std::memory_order_relaxed)) /
                                         static_cast<double> (job.sourceSamples));
    const auto elapsed = (nowMs() - startedAt) / 1000.0;
    if (elapsed > 1.0 && done > 0.0)
        return elapsed * (1.0 - done) / done;
    return job.work * (1.0 - done) / samplesPerSecond;
}

double StretchedAudioCache::secondsUntilReady (const std::vector<StretchRequest>& requests)
{
    JUCE_ASSERT_MESSAGE_THREAD
    collect();

    std::vector<const Job*> needed;
    for (const auto& request : requests)
        if (const auto found = entries.find (keyOf (request)); found != entries.end() && found->second.job != nullptr)
            needed.push_back (found->second.job.get());
    if (needed.empty())
        return 0.0;

    // Plays the queue through: each worker finishes its job, then takes the next one.
    std::vector<double> busy (static_cast<std::size_t> (workerCount()), 0.0);
    double last = 0.0;
    const auto take = [&] (const Job& job)
    {
        auto& worker = *std::min_element (busy.begin(), busy.end());
        worker += secondsLeft (job);
        if (std::find (needed.begin(), needed.end(), &job) != needed.end())
            last = std::max (last, worker);
    };
    std::vector<std::shared_ptr<Job>> waiting;
    {
        const std::lock_guard lock (queueLock);
        waiting.assign (queue.begin(), queue.end());
    }
    for (const auto& [key, entry] : entries)
        if (entry.job != nullptr && std::find (waiting.begin(), waiting.end(), entry.job) == waiting.end())
            take (*entry.job);
    for (const auto& job : waiting)
        take (*job);
    return std::max (last, 0.01); // not finished
}

int StretchedAudioCache::readyCount() const
{
    return static_cast<int> (
        std::count_if (entries.begin(), entries.end(), [] (const auto& entry) { return entry.second.isReady(); }));
}

void StretchedAudioCache::handleAsyncUpdate()
{
    collect();
    notifyUsers();
}

void StretchedAudioCache::notifyUsers()
{
    // A user may go away or change its set in the callback.
    const auto toNotify = users;
    for (auto* user : toNotify)
        if (std::find (users.begin(), users.end(), user) != users.end() && !user->wanted.empty())
            user->stretchedAudioChanged();
}

void StretchedAudioCache::timerCallback()
{
    collect();
    if (retryAfterDiskChange())
        notifyUsers();
    deleteOldCopies();
    scheduleUpkeep();
}

bool StretchedAudioCache::needsUpkeep() const
{
    return unwantedBytes() > byteBudget ||
           std::any_of (entries.begin(), entries.end(), [] (const auto& entry) { return entry.second.writeFailed; });
}

void StretchedAudioCache::scheduleUpkeep()
{
    if (!needsUpkeep())
        stopTimer();
    else if (!isTimerRunning())
        startTimer (upkeepIntervalMs);
}

std::int64_t StretchedAudioCache::bytesFree() const
{
    return hooks.bytesFree ? hooks.bytesFree() : folder.getParentDirectory().getBytesFreeOnVolume();
}

bool StretchedAudioCache::retryAfterDiskChange()
{
    const auto freeNow = bytesFree();
    const auto erased = std::erase_if (entries,
                                       [freeNow] (const auto& item)
                                       {
                                           const auto& entry = item.second;
                                           if (!entry.writeFailed || freeNow < entry.bytesNeeded)
                                               return false;
                                           // There was enough space by the numbers, but writing failed: only clearly
                                           // more space is a reason to do the work again.
                                           const auto more =
                                               entry.bytesFreeAtFailure < entry.bytesNeeded
                                                   ? std::int64_t{0}
                                                   : std::max<std::int64_t> (1000000, entry.bytesNeeded / 10);
                                           return freeNow >= entry.bytesFreeAtFailure + more;
                                       });
    if (erased == 0)
        return false;
    update();
    return true;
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
            if (const auto seconds = (nowMs() - job->startedAt.load()) / 1000.0; seconds > 0.5 && job->work > 0.0)
                samplesPerSecond = (samplesPerSecond + job->work / seconds) / 2.0;
        }
        else
        {
            entry.error = job->result.error.empty() ? "The stretch was cancelled" : job->result.error;
            entry.writeFailed = job->result.writeFailed;
            entry.bytesNeeded = job->result.bytesNeeded;
            entry.bytesFreeAtFailure = bytesFree();
            scheduleUpkeep();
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
    for (auto it = entries.begin(); it != entries.end();)
    {
        auto& entry = it->second;
        if (wanted.count (it->first) > 0)
        {
            entry.unwantedSince = 0.0;
            ++it;
            continue;
        }
        if (entry.isReady())
        {
            if (entry.unwantedSince <= 0.0)
                entry.unwantedSince = nowMs();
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

    for (const auto& [key, request] : wanted)
        if (entries.count (key) == 0)
            start (key, request);
    scheduleUpkeep();
}

std::int64_t StretchedAudioCache::unwantedBytes() const
{
    std::int64_t bytes = 0;
    for (const auto& [key, entry] : entries)
        if (entry.isReady() && entry.unwantedSince > 0.0)
            bytes += entry.bytes;
    return bytes;
}

void StretchedAudioCache::deleteOldCopies()
{
    std::vector<std::map<std::string, Entry>::iterator> old;
    for (auto it = entries.begin(); it != entries.end(); ++it)
        if (it->second.isReady() && it->second.unwantedSince > 0.0 &&
            nowMs() - it->second.unwantedSince >= keepUnwantedMs)
            old.push_back (it);
    std::sort (old.begin(), old.end(),
               [] (const auto& a, const auto& b) { return a->second.lastUse < b->second.lastUse; });

    auto bytes = unwantedBytes();
    for (const auto& it : old)
    {
        if (bytes <= byteBudget)
            break;
        if (!deleteFile (it->second))
            continue; // tried again later
        bytes -= it->second.bytes;
        entries.erase (it);
    }
}

void StretchedAudioCache::start (const std::string& key, const StretchRequest& request)
{
    auto& entry = entries[key];
    if (folderLock == nullptr)
    {
        folderLock = std::make_unique<juce::InterProcessLock> (folder.getFileName());
        folderLock->enter (0);
    }
    if (!folder.isDirectory() && folder.createDirectory().failed())
    {
        entry.error = "Cannot create the folder " + folder.getFullPathName().toStdString();
        entry.writeFailed = true;
        entry.bytesFreeAtFailure = bytesFree();
        return;
    }

    // Never the same name twice: Tracktion caches information about files by their path.
    entry.file = folder.getChildFile (juce::String (++fileCounter) + ".wav");
    entry.job = std::make_shared<Job>();
    entry.job->source = request.source;
    entry.job->destination = entry.file;
    entry.job->settings = {request.timeRatio, request.semitones,
                           request.map == nullptr ? std::vector<audio::TimeMapPoint>{} : request.map->points};
    entry.job->stretch = hooks.stretch ? hooks.stretch : StretchFunction (audio::stretchAudioFile);
    if (const auto info = probeAudioFile (request.source); std::holds_alternative<AudioFileInfo> (info))
    {
        const auto& source = std::get<AudioFileInfo> (info);
        entry.job->sourceSamples = source.lengthInSamples;
        entry.job->work = audio::stretchWork (entry.job->settings, source.lengthInSamples, source.sampleRate) *
                          static_cast<double> (source.numChannels);
    }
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
