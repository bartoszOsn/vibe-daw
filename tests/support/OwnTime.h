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

    Everything the engine does or waits for counts in full: its own work, locks, disk access, sleeping.
    - Windows: a wall clock, while this object raises the priority of the thread, so that ordinary threads do not take
      the CPU from it.
    - Linux: a wall clock if the thread waited for something (a voluntary context switch); otherwise it only computed,
      and its CPU time is the result.
    - Other systems: a wall clock.

    Does not show if so many threads of the engine compute that they leave no core for the message thread. So tests
    print the wall time next to it: much more wall time than own time on an idle machine is a sign of that.
*/
class OwnTime final
{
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
        std::chrono::steady_clock::time_point start;
#if JUCE_LINUX
        double cpuMilliseconds = 0.0;
        long waits = 0;
#endif
    };
    [[nodiscard]] Span start() const { return Span (*this); }

private:
#if JUCE_WINDOWS
    int priorityBefore = 0;
#endif
};
} // namespace vibe::test
