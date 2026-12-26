#pragma once

// T-215: how long the engine makes the message thread busy or waiting, for tests with a time limit per command.

#include <juce_core/juce_core.h>

#include <chrono>

namespace vibe::test
{
/**
    Measures work on the calling thread without the time in which other programs had the CPU. Tests run in parallel on
    CI machines with 4 cores, where a thread that is ready to run waits up to about 80 ms for a core; a wall clock then
    measures the machine, not the engine.

    What the thread does, and what it is blocked in, counts in full: its own work, locks, disk access, sleeping. (Not a
    wait that spins with yield() on Linux, see below.)

    - Windows: a wall clock, while this object raises the priority of the thread, so that ordinary threads do not take
      the CPU from it.
    - Linux: a wall clock minus the time in which this thread was ready to run but had no core. The kernel counts that
      exactly (/proc/thread-self/schedstat). While the thread is blocked it is not ready to run, so a blocked wait for
      another thread counts in full, also if that one has no core.
    - Other systems: a wall clock.

    Use it only on the thread that made it. On Linux two things do not show:

    - Another thread of the engine takes the core of this one; one thread is enough. T-106 was of this kind (real-time
      threads, about 950 ms). "T-106 AC1 a headless engine playing a project runs no real-time threads" guards that,
      where real-time scheduling is permitted.

    - A wait spins with yield() (NullAudioDevice.cpp, juce::SpinLock) while something else wants the core: the thread
      stays ready to run. 300 ms of it on a busy core count as about 1 ms.

    So tests print the wall time next to it: much more wall time than own time on an idle machine is a sign of these.
*/
class OwnTime final
{
    struct Reading
    {
        std::chrono::steady_clock::time_point wall;
        std::chrono::nanoseconds coreWait{}; ///< since the thread started
    };

public:
    OwnTime();
    ~OwnTime();
    OwnTime (const OwnTime&) = delete;
    OwnTime& operator= (const OwnTime&) = delete;

    /** The time since its construction, in milliseconds. */
    class Span final
    {
    public:
        explicit Span (const OwnTime&);
        [[nodiscard]] double milliseconds() const;
        /** The same with a wall clock, to print it; it also contains the time in which other programs had the CPU. */
        [[nodiscard]] double wallMilliseconds() const;

    private:
        const OwnTime& ownTime;
        const Reading start;
    };
    [[nodiscard]] Span start() const { return Span (*this); }

private:
    [[nodiscard]] std::chrono::nanoseconds coreWait() const;
    [[nodiscard]] Reading now() const;

#if JUCE_WINDOWS
    int priorityBefore = 0;
#elif JUCE_LINUX
    int schedstat = -1; ///< without it (a kernel that does not count): a wall clock
#endif
};
} // namespace vibe::test
