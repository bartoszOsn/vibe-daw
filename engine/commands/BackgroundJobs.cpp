#include "vibe/commands/BackgroundJobs.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <utility>

namespace vibe::commands
{
class BackgroundJobs::Job final : public juce::Thread
{
public:
    Job (BackgroundJobs& jobsToTell, Owner ownerOfJob, BackgroundWork workToDo, Done callback)
        : juce::Thread ("Vibe background job")
        , owner (ownerOfJob)
        , done (std::move (callback))
        , jobs (jobsToTell)
        , work (std::move (workToDo))
    {
    }
    ~Job() override { stopThread (-1); }

    void run() override
    {
        result = work (TaskControl (cancelled));
        finished.store (true, std::memory_order_release);
        jobs.triggerAsyncUpdate();
    }

    const Owner owner;
    const Done done;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> finished{false};
    std::optional<CommandResult> result; ///< valid once finished

private:
    BackgroundJobs& jobs;
    BackgroundWork work;
};

BackgroundJobs::BackgroundJobs() = default;

BackgroundJobs::~BackgroundJobs()
{
    stop();
}

void BackgroundJobs::start (Owner owner, BackgroundWork work, Done done)
{
    JUCE_ASSERT_MESSAGE_THREAD
    jobs.push_back (std::make_unique<Job> (*this, owner, std::move (work), std::move (done)));
    if (jobs.size() == 1)
        startNext();
}

void BackgroundJobs::startNext()
{
    // Not a lower priority: on Windows a thread gets next to nothing while others of a higher priority keep the
    // processor busy, so a render beside any busy program would not end (docs/decisions/T-213.md, T-213-3).
    if (jobs.empty() || jobs.front()->startThread (juce::Thread::Priority::normal))
        return;
    jobs.front()->result = CommandResult::failure (ErrorCode::internalError, "Cannot start a thread");
    jobs.front()->finished = true;
    triggerAsyncUpdate();
}

void BackgroundJobs::handleAsyncUpdate()
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (jobs.empty() || !jobs.front()->finished.load (std::memory_order_acquire))
        return;
    auto job = std::move (jobs.front());
    jobs.pop_front();
    startNext();
    const bool wanted = !job->cancelled.load();
    const auto result = std::move (job->result);
    const auto done = job->done;
    job.reset(); // what it used goes first
    if (wanted && done)
        done (*result);
}

void BackgroundJobs::cancel (Owner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD
    for (auto& job : jobs)
        if (job->owner == owner)
            job->cancelled = true;
    // Those that did not start yet. The first one runs, or has just finished.
    if (jobs.size() > 1)
        jobs.erase (std::remove_if (std::next (jobs.begin()), jobs.end(),
                                    [owner] (const auto& job) { return job->owner == owner; }),
                    jobs.end());
}

void BackgroundJobs::stop()
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (!jobs.empty())
    {
        jobs.front()->cancelled = true;
        jobs.front()->stopThread (-1); // a step that waits for the message thread gives up
    }
    jobs.clear();
    cancelPendingUpdate();
}
} // namespace vibe::commands
