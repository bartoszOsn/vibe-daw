#include "vibe/model/TempoDetections.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <exception>
#include <utility>

namespace vibe::model
{
namespace
{
constexpr int blockSize = 16384;
/** Outcomes kept (more only while requests hold them): each has the beats of a file, a few KB for a song. */
constexpr std::size_t maxKept = 64;

AudioFileFailure failure (AudioFileError error, std::string message, const juce::File& file)
{
    return AudioFileFailure{error, std::move (message), file.getFullPathName().toStdString()};
}
} // namespace

TempoDetections::Outcome detectFileTempo (const juce::File& file, const std::atomic<bool>& cancel)
{
    const auto info = probeAudioFile (file);
    if (const auto* problem = std::get_if<AudioFileFailure> (&info))
        return *problem;
    const auto reader = createAudioFileReader (file);
    if (reader == nullptr)
        return failure (AudioFileError::ioError, "Cannot read the audio file", file);

    const auto channels = std::min (2, static_cast<int> (reader->numChannels));
    analysis::OnsetAnalyser analyser (reader->sampleRate, channels);
    analysis::TransientFinder hits (reader->sampleRate, channels);
    juce::AudioBuffer<float> block (channels, blockSize);
    for (std::int64_t position = 0; position < reader->lengthInSamples; position += blockSize)
    {
        if (cancel)
            return failure (AudioFileError::ioError, "The engine is shutting down", file);
        const auto count = static_cast<int> (std::min<std::int64_t> (blockSize, reader->lengthInSamples - position));
        if (!reader->read (block.getArrayOfWritePointers(), channels, position, count))
            return failure (AudioFileError::ioError, "Cannot read the audio file", file);
        analyser.process (block.getArrayOfReadPointers(), count);
        hits.process (block.getArrayOfReadPointers(), count);
    }
    const auto onsets = analyser.finish();
    auto detection = analysis::detectTempo (onsets, &cancel);
    if (cancel)
        return failure (AudioFileError::ioError, "The engine is shutting down", file);
    detection.transients = hits.find (onsets);
    return detection;
}

class TempoDetections::Worker final : public juce::Thread
{
public:
    explicit Worker (TempoDetections& detectionsToServe)
        : juce::Thread ("Vibe tempo detection")
        , detections (detectionsToServe)
    {
        startThread (juce::Thread::Priority::low);
    }
    ~Worker() override { stopThread (-1); } // `stopping` is set before

    void run() override { detections.run(); }

private:
    TempoDetections& detections;
};

TempoDetections::TempoDetections()
    : detect (detectFileTempo)
{
}

TempoDetections::~TempoDetections()
{
    {
        const std::lock_guard guard (lock);
        stopping = true;
    }
    changed.notify_all();
    worker.reset(); // waits for it
}

void TempoDetections::run()
{
    for (;;)
    {
        std::shared_ptr<Job> job;
        {
            std::unique_lock guard (lock);
            changed.wait (guard, [this] { return stopping || !queue.empty(); });
            if (stopping)
                return;
            job = std::move (queue.front());
            queue.pop_front();
        }

        // Nothing may leave the thread: it would end the process.
        std::shared_ptr<const Outcome> outcome;
        try
        {
            outcome = std::make_shared<const Outcome> (job->detect (job->file, stopping));
        }
        catch (const std::exception& error)
        {
            outcome = std::make_shared<const Outcome> (
                failure (AudioFileError::ioError, std::string ("Tempo detection failed: ") + error.what(), job->file));
        }
        {
            const std::lock_guard guard (lock);
            job->outcome = std::move (outcome);
            job->finished = true;
        }
        changed.notify_all();
    }
}

std::shared_ptr<TempoDetections::Job> TempoDetections::jobFor (const juce::File& file)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto& job = jobs[audioFileIdentity (file)];
    const auto failed = [] (const Job& candidate)
    { return candidate.finished && std::holds_alternative<AudioFileFailure> (*candidate.outcome); };
    if (job == nullptr || (failed (*job) && !job->isHeld()))
    {
        job = std::make_shared<Job>();
        job->file = file;
        job->detect = detect;
        {
            const std::lock_guard guard (lock);
            queue.push_back (job);
        }
        if (worker == nullptr)
            worker = std::make_unique<Worker> (*this);
        changed.notify_all();
    }
    job->lastUse = ++useCounter;
    const auto result = job;

    // Forget what was not used for the longest time, but nothing that is still being worked on or that a request needs.
    while (jobs.size() > maxKept)
    {
        auto oldest = jobs.end();
        for (auto it = jobs.begin(); it != jobs.end(); ++it)
            if (it->second->finished && !it->second->isHeld() && it->second->lastUse != useCounter &&
                (oldest == jobs.end() || it->second->lastUse < oldest->second->lastUse))
                oldest = it;
        if (oldest == jobs.end())
            break;
        jobs.erase (oldest);
    }
    return result;
}

bool TempoDetections::Hold::isFinished() const
{
    return std::all_of (jobs.begin(), jobs.end(), [] (const auto& job) { return job->finished.load(); });
}

TempoDetections::Hold TempoDetections::hold (const std::vector<juce::File>& files)
{
    Hold result;
    for (const auto& file : files)
    {
        const auto job = jobFor (file);
        result.holding.push_back (job->holders);
        result.jobs.push_back (job);
    }
    return result;
}

void TempoDetections::shareOutcome (const juce::File& source, const juce::File& copy)
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (const auto known = jobs.find (audioFileIdentity (source)); known != jobs.end())
    {
        const auto job = known->second;
        auto& own = jobs[audioFileIdentity (copy)];
        if (own == nullptr || job->finished)
            own = job;
    }
}

std::shared_ptr<const TempoDetections::Outcome> TempoDetections::get (const juce::File& file)
{
    const auto job = jobFor (file);
    std::unique_lock guard (lock);
    if (mayWait)
        changed.wait (guard, [&job] { return job->outcome != nullptr; });
    return job->outcome; // a failure that nobody holds is replaced by the next jobFor()
}
} // namespace vibe::model
