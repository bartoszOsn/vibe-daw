#pragma once

#include "vibe/commands/BackgroundJobs.h"

#include <juce_core/juce_core.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

namespace vibe::test
{
/** T-213: background jobs that go on until release(), so that a test does not depend on how fast a render is. */
class WaitingJobs final
{
public:
    WaitingJobs (commands::BackgroundJobs& jobs, std::size_t count)
    {
        for (std::size_t i = 0; i < count; ++i)
            jobs.start (0,
                        [flag = released] (const TaskControl& control)
                        {
                            while (!flag->load() && !control.isCancelled())
                                std::this_thread::sleep_for (std::chrono::milliseconds (2));
                            return commands::CommandResult::success (nlohmann::json::object());
                        },
                        {});
    }
    ~WaitingJobs() { release(); }
    WaitingJobs (const WaitingJobs&) = delete;
    WaitingJobs& operator= (const WaitingJobs&) = delete;

    void release() { released->store (true); }

private:
    std::shared_ptr<std::atomic<bool>> released = std::make_shared<std::atomic<bool>> (false);
};
} // namespace vibe::test
