#include "vibe/BackgroundTask.h"

#include <tracktion_engine/tracktion_engine.h>

#include <stdexcept>

namespace vibe
{
namespace
{
/** False if the thread was told to exit before the message thread got to it. */
bool callOnMessageThread (const std::function<void()>& step, std::exception_ptr& thrown)
{
    jassert (juce::Thread::getCurrentThread() != nullptr);
    if (juce::Thread::currentThreadShouldExit())
        return false;
    try
    {
        // Waits for the message loop, or until this juce::Thread is told to exit.
        return tracktion::callBlocking (
            [&]
            {
                try
                {
                    step();
                }
                catch (...)
                {
                    thrown = std::current_exception();
                }
            });
    }
    catch (const std::runtime_error&)
    {
        return false;
    }
}
} // namespace

bool TaskControl::isCancelled() const noexcept
{
    return cancelled.load() || juce::Thread::currentThreadShouldExit();
}

void TaskControl::throwIfCancelled() const
{
    if (isCancelled())
        throw TaskCancelled();
}

void TaskControl::onMessageThread (const std::function<void()>& step) const
{
    throwIfCancelled();
    std::exception_ptr thrown;
    if (!callOnMessageThread (step, thrown))
        throw TaskCancelled();
    if (thrown != nullptr)
        std::rethrow_exception (thrown);
}

bool TaskControl::cleanUpOnMessageThread (const std::function<void()>& step) const noexcept
{
    std::exception_ptr thrown;
    return callOnMessageThread (step, thrown);
}

void runWithMessageLoop (const std::function<void (const TaskControl&)>& work, const std::function<bool()>& runMessages)
{
    JUCE_ASSERT_MESSAGE_THREAD

    class Worker final : public juce::Thread
    {
    public:
        explicit Worker (const std::function<void (const TaskControl&)>& workToDo)
            : juce::Thread ("Vibe background task")
            , todo (workToDo)
        {
        }
        ~Worker() override { stopThread (-1); }

        void run() override
        {
            try
            {
                todo (TaskControl (cancelled));
            }
            catch (...)
            {
                thrown = std::current_exception();
            }
            finished.store (true, std::memory_order_release);
        }

        const std::function<void (const TaskControl&)>& todo;
        std::atomic<bool> cancelled{false};
        std::atomic<bool> finished{false};
        std::exception_ptr thrown; ///< valid once finished
    };

    Worker worker (work);
    if (!worker.startThread())
        throw std::runtime_error ("Cannot start a thread");
    while (!worker.finished.load (std::memory_order_acquire))
        if (!(runMessages ? runMessages() : juce::MessageManager::getInstance()->runDispatchLoopUntil (5)))
        {
            worker.cancelled = true;
            break;
        }
    worker.stopThread (-1);
    if (worker.thrown != nullptr)
        std::rethrow_exception (worker.thrown);
}
} // namespace vibe
