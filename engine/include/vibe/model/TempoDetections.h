#pragma once

#include "vibe/analysis/TempoDetection.h"
#include "vibe/model/AudioFiles.h"

#include <juce_core/juce_core.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace vibe::model
{
/**
    The tempo of audio files (T-133, docs/decisions/T-133.md) and their hits (T-134), found on a low priority thread and
   kept, so asking again for the same content is immediate.

    A command that needs a tempo calls get(), which waits for it. The RPC server does the waiting in its queue instead
    (hold(), as for stretched audio, T-132), so that other clients' commands run meanwhile.

    Message thread only.
*/
class TempoDetections final
{
public:
    using Outcome = std::variant<analysis::TempoDetection, AudioFileFailure>;
    /** Runs on the worker thread; may stop early, with any outcome, once `cancel` is true. */
    using DetectFunction = std::function<Outcome (const juce::File& file, const std::atomic<bool>& cancel)>;

    /** Detects with detectFileTempo(). */
    TempoDetections();
    ~TempoDetections();
    TempoDetections (const TempoDetections&) = delete;
    TempoDetections& operator= (const TempoDetections&) = delete;

private:
    struct Job;

public:
    /** The outcomes a request needs. While it exists none of them is forgotten, not even a failure. */
    class Hold
    {
    public:
        /** True if get() would return an outcome for each file at once. */
        [[nodiscard]] bool isFinished() const;

    private:
        friend class TempoDetections;
        std::vector<std::shared_ptr<const Job>> jobs;
        std::vector<std::shared_ptr<const int>> holding; ///< Job::holders of each
    };

    /** Starts the detection for each of `files` that has no outcome yet. A failure that nobody holds is tried again. */
    [[nodiscard]] Hold hold (const std::vector<juce::File>& files);

    /** The outcome for `file`. Waits for it, except during a ScopedNoWaiting: then nullptr if it is not finished. A
        failure is forgotten, unless somebody holds it, so the next call tries again. */
    [[nodiscard]] std::shared_ptr<const Outcome> get (const juce::File& file);

    /** T-212: `copy` has the content of `source`: what is known about the tempo of `source`, or being found out, counts
        for it, too. */
    void shareOutcome (const juce::File& source, const juce::File& copy);

    /** While it exists, get() never waits. For callers that did the waiting before (the RPC server). */
    class ScopedNoWaiting
    {
    public:
        explicit ScopedNoWaiting (TempoDetections& detectionsToUse) noexcept
            : detections (detectionsToUse)
            , previous (std::exchange (detectionsToUse.mayWait, false))
        {
        }
        ~ScopedNoWaiting() { detections.mayWait = previous; }
        ScopedNoWaiting (const ScopedNoWaiting&) = delete;
        ScopedNoWaiting& operator= (const ScopedNoWaiting&) = delete;

    private:
        TempoDetections& detections;
        bool previous;
    };

    /** Tests only. */
    void setDetectFunctionForTests (DetectFunction function) { detect = std::move (function); }

private:
    /** Shared with the worker thread. */
    struct Job
    {
        juce::File file;
        DetectFunction detect;
        std::atomic<bool> finished{false};
        std::shared_ptr<const Outcome> outcome; ///< set before `finished`, then constant
        std::uint64_t lastUse = 0;              ///< message thread only
        /** Shared with every Hold; message thread only. */
        const std::shared_ptr<const int> holders = std::make_shared<const int> (0);

        [[nodiscard]] bool isHeld() const noexcept { return holders.use_count() > 1; }
    };

    class Worker;

    /** The job for `file`, started if there is none, or only a failure that nobody holds. */
    std::shared_ptr<Job> jobFor (const juce::File& file);
    void run(); ///< the worker thread

    DetectFunction detect;
    bool mayWait = true;
    std::uint64_t useCounter = 0;
    std::map<std::string, std::shared_ptr<Job>> jobs; ///< by audioFileIdentity()

    std::mutex lock;
    std::condition_variable changed; ///< a job was queued or finished, or `stopping`
    std::deque<std::shared_ptr<Job>> queue;
    std::atomic<bool> stopping{false}; ///< changed only with the lock held
    std::unique_ptr<Worker> worker;    ///< made with the first job
};

/** Reads `file` (WAV, AIFF or FLAC) in blocks and detects its tempo and its hits. Any thread but the audio thread. */
[[nodiscard]] TempoDetections::Outcome detectFileTempo (const juce::File& file, const std::atomic<bool>& cancel);
} // namespace vibe::model
