#pragma once

#include <atomic>
#include <exception>
#include <functional>

namespace vibe
{
/** Thrown inside a background task that was given up (TaskControl). */
class TaskCancelled final : public std::exception
{
public:
    [[nodiscard]] const char* what() const noexcept override { return "the engine is shutting down"; }
};

/**
    T-213: what long work on another thread (a render, an analysis) needs: a way to the message thread for the steps
   that Tracktion, JUCE and plug-ins only allow there, and the wish to stop. Keep each step short: between two steps the
    message thread serves commands and the window.

    The thread must be a juce::Thread. When it is told to exit (the engine quits), steps that wait for the message
    thread give up; the message thread may then be the one that waits for this thread.
*/
class TaskControl final
{
public:
    explicit TaskControl (const std::atomic<bool>& cancelledFlag) noexcept
        : cancelled (cancelledFlag)
    {
    }

    /** True if the result is no longer wanted. Any thread. */
    [[nodiscard]] bool isCancelled() const noexcept;
    /** Throws TaskCancelled if so. */
    void throwIfCancelled() const;

    /** Runs `step` on the message thread and waits for it. Rethrows what it throws; throws TaskCancelled if the task
       was given up (then `step` did not run). */
    void onMessageThread (const std::function<void()>& step) const;

    /** The same for giving back what a task used: runs after a cancellation too, and never throws. False if it could
       not run because the engine quits; the message thread then has to do it, after this thread has ended. */
    bool cleanUpOnMessageThread (const std::function<void()>& step) const noexcept;

private:
    const std::atomic<bool>& cancelled;
};

/** Message thread: runs `work` on a thread of its own and the message loop (nested) until it is done. Rethrows what it
    throws; if the message loop is asked to quit, the work is cancelled. `runMessages` runs the message loop for a
   moment in place of the usual 5 ms and returns false to cancel. */
void runWithMessageLoop (const std::function<void (const TaskControl&)>& work,
                         const std::function<bool()>& runMessages = {});
} // namespace vibe
