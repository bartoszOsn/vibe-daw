#include "vibe/commands/FileReads.h"

#include <algorithm>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace vibe::commands
{
namespace
{
using Clock = std::chrono::steady_clock;

constexpr int pollMilliseconds = 5;
constexpr std::chrono::milliseconds shutdownLimit{1000};

CommandResult tooSlow (std::chrono::milliseconds limit)
{
    return CommandResult::failure (ErrorCode::ioError, "Reading the file took more than " +
                                                           std::to_string (limit.count() / 1000) +
                                                           " s and was given up; its drive may not answer");
}

CommandResult tooMany (const std::string& what)
{
    return CommandResult::failure (ErrorCode::limitExceeded, what);
}
} // namespace

struct FileReads::Read
{
    Owner owner = 0;
    Work work;
    Done done;
    Clock::time_point deadline;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> finished{false};
    std::optional<CommandResult> result; ///< valid once finished
};

FileReads::FileReads() = default;

FileReads::~FileReads()
{
    stop();
}

void FileReads::start (Owner owner, Work work, Done done)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto read = std::make_shared<Read>();
    read->owner = owner;
    read->work = std::move (work);
    read->done = std::move (done);
    waiting.push_back (std::move (read));
    if (waiting.size() > maxWaiting)
    {
        // Answered by the timer like the others.
        waiting.back()->result = tooMany ("Too many files are waiting to be read; try again later");
        waiting.back()->finished = true;
        running.push_back (std::move (waiting.back()));
        waiting.pop_back();
    }
    timer.startTimer (pollMilliseconds);
}

void FileReads::run (const std::shared_ptr<Read>& read)
{
    read->deadline = Clock::now() + timeLimit;
    try
    {
        std::thread (
            [read]
            {
                read->result = read->work (read->cancelled);
                read->finished.store (true, std::memory_order_release);
            })
            .detach();
    }
    catch (const std::system_error&)
    {
        read->result = CommandResult::failure (ErrorCode::internalError, "Cannot start a thread");
        read->finished = true;
    }
    running.push_back (read);
}

void FileReads::abandon (const std::shared_ptr<Read>& read)
{
    read->cancelled = true;
    leftBehind.push_back (read);
}

std::size_t FileReads::abandoned()
{
    std::erase_if (leftBehind, [] (const auto& read) { return read->finished.load (std::memory_order_acquire); });
    return leftBehind.size();
}

void FileReads::update()
{
    JUCE_ASSERT_MESSAGE_THREAD
    std::vector<std::pair<Done, CommandResult>> results;
    const auto now = Clock::now();
    std::erase_if (running,
                   [&] (const std::shared_ptr<Read>& read)
                   {
                       if (read->finished.load (std::memory_order_acquire))
                       {
                           results.emplace_back (std::move (read->done), std::move (*read->result));
                           return true;
                       }
                       if (now < read->deadline)
                           return false;
                       results.emplace_back (std::move (read->done), tooSlow (timeLimit));
                       abandon (read);
                       return true;
                   });
    if (abandoned() >= maxAbandoned)
    {
        for (const auto& read : std::exchange (waiting, {}))
            results.emplace_back (std::move (read->done),
                                  tooMany ("Too many files are still being read; their drive may not answer"));
    }
    while (!waiting.empty() && running.size() < maxRunning)
    {
        run (waiting.front());
        waiting.pop_front();
    }
    if (running.empty())
        timer.stopTimer();
    // Last: they may start or stop reads.
    for (auto& [done, result] : results)
        if (done)
            done (std::move (result));
}

void FileReads::cancel (Owner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD
    std::erase_if (waiting, [owner] (const auto& read) { return read->owner == owner; });
    std::erase_if (running,
                   [&] (const std::shared_ptr<Read>& read)
                   {
                       if (read->owner != owner)
                           return false;
                       abandon (read);
                       return true;
                   });
}

void FileReads::stop()
{
    JUCE_ASSERT_MESSAGE_THREAD
    timer.stopTimer();
    waiting.clear();
    for (const auto& read : std::exchange (running, {}))
        abandon (read);
    const auto deadline = Clock::now() + shutdownLimit;
    while (abandoned() > 0 && Clock::now() < deadline)
        std::this_thread::sleep_for (std::chrono::milliseconds (2));
}
} // namespace vibe::commands
