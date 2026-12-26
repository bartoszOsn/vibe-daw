#pragma once

#include "vibe/BackgroundTask.h"
#include "vibe/commands/CommandResult.h"

#include <juce_events/juce_events.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>

namespace vibe::commands
{
/** The long part of a command that runs in the background, on a juce::Thread of its own. Must not throw. Destroyed on
   the message thread. */
using BackgroundWork = std::function<CommandResult (const TaskControl&)>;

/**
    T-213: the renders and analyses that run beside the commands (CommandDispatcher::dispatchInBackground()).

    One runs at a time, in the order in which they were started: two at once would each take twice as long, need the
    memory of two copies of the project and leave less of the processor to playback. Each one has the state of the
    project from when it was started, however long it waits.

    Message thread only.
*/
class BackgroundJobs final : private juce::AsyncUpdater
{
public:
    /** Gets the result on the message thread, unless the job was cancelled. */
    using Done = std::function<void (CommandResult)>;
    using Owner = std::uint64_t;

    /** Jobs that have not finished; one more has to wait outside (each holds a copy of the project's state). */
    static constexpr std::size_t maxJobs = 8;

    BackgroundJobs();
    ~BackgroundJobs() override;
    BackgroundJobs (const BackgroundJobs&) = delete;
    BackgroundJobs& operator= (const BackgroundJobs&) = delete;

    void start (Owner owner, BackgroundWork work, Done done);

    [[nodiscard]] bool isFull() const noexcept { return size() >= maxJobs; }
    /** Unfinished jobs, also cancelled ones that have not stopped yet. */
    [[nodiscard]] std::size_t size() const noexcept { return jobs.size(); }

    /** Gives up the jobs of an owner that is gone. The running one stops after its current audio block, or after the
        current step if it is not rendering. */
    void cancel (Owner owner);

    /** Gives up everything and waits until the thread has ended. */
    void stop();

private:
    class Job;

    void handleAsyncUpdate() override;
    void startNext();

    std::deque<std::unique_ptr<Job>> jobs; ///< only the first one runs
};
} // namespace vibe::commands
