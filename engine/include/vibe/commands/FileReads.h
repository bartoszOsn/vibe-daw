#pragma once

#include "vibe/commands/BackgroundJobs.h"
#include "vibe/commands/CommandResult.h"

#include <juce_events/juce_events.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

namespace vibe::commands
{
/**
    T-149: short looks at files that run beside the commands and beside BackgroundJobs (samples.getPeaks).

    A drive may never answer. So a read has a time limit; then it fails, and its thread is left behind. For the same
    reason the work must own all it uses: files and values, no engine, no message thread. Quitting does not wait for a
    thread that hangs.

    Message thread only.
*/
class FileReads final
{
public:
    /** Must not throw, and should stop early, with any result, once `cancelled` is true. */
    using Work = std::function<CommandResult (const std::atomic<bool>& cancelled)>;
    /** Gets the result on the message thread, unless the read was cancelled. */
    using Done = BackgroundJobs::Done;
    using Owner = BackgroundJobs::Owner;

    /** Reads at the same time; the others wait for their turn, and their time limit begins with it. */
    static constexpr std::size_t maxRunning = 2;
    /** Threads left behind that have not ended. With that many no more are started: every read fails at once. */
    static constexpr std::size_t maxAbandoned = 16;
    static constexpr std::size_t maxWaiting = 256;

    FileReads();
    ~FileReads();
    FileReads (const FileReads&) = delete;
    FileReads& operator= (const FileReads&) = delete;

    void start (Owner owner, Work work, Done done);

    /** Gives up the reads of an owner that is gone. */
    void cancel (Owner owner);

    /** Gives up everything. Waits a moment for the threads, so that only those that hang are left behind. */
    void stop();

    /** Threads that were left behind and have not ended yet. */
    [[nodiscard]] std::size_t abandoned();

    /** Tests shorten it. */
    std::chrono::milliseconds timeLimit{10'000};

private:
    struct Read;

    void update();
    void run (const std::shared_ptr<Read>& read);
    void abandon (const std::shared_ptr<Read>& read);

    std::deque<std::shared_ptr<Read>> waiting;
    std::vector<std::shared_ptr<Read>> running;
    std::vector<std::shared_ptr<Read>> leftBehind;
    juce::TimedCallback timer{[this] { update(); }}; ///< a thread that outlives the engine cannot call it
};
} // namespace vibe::commands
