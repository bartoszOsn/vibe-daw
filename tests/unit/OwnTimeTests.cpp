// T-215 AC2: the time measurement of the tests with a limit per command still counts all that the engine does.

#include "support/OwnTime.h"
#include "support/TestEngine.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <thread>

#if JUCE_LINUX
#include <ctime>
#include <fcntl.h>
#include <sched.h>
#include <sys/file.h>
#include <unistd.h>
#endif

using vibe::test::OwnTime;

namespace
{
/** Computes until `span` says that `milliseconds` have passed; at most 10 s. */
void computeFor (const OwnTime::Span& span, double milliseconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds (10);
    while (span.milliseconds() < milliseconds && std::chrono::steady_clock::now() < end)
    {
    }
}

#if JUCE_LINUX
/** Another thread that computes all the time on the core of this thread, which may not use other cores meanwhile. */
class SharedCore final
{
public:
    SharedCore()
    {
        REQUIRE (::sched_getaffinity (0, sizeof (before), &before) == 0);
        cpu_set_t one;
        CPU_ZERO (&one);
        CPU_SET (static_cast<std::size_t> (::sched_getcpu()), &one);
        REQUIRE (::sched_setaffinity (0, sizeof (one), &one) == 0);
        rival = std::thread ( // inherits the core
            [this]
            {
                while (!stopping)
                {
                }
            });
    }
    ~SharedCore()
    {
        stopping = true;
        rival.join();
        ::sched_setaffinity (0, sizeof (before), &before);
    }
    SharedCore (const SharedCore&) = delete;
    SharedCore& operator= (const SharedCore&) = delete;

private:
    cpu_set_t before{};
    std::atomic<bool> stopping{false};
    std::thread rival;
};

double threadCpuMilliseconds()
{
    timespec time{};
    ::clock_gettime (CLOCK_THREAD_CPUTIME_ID, &time);
    return static_cast<double> (time.tv_sec) * 1.0e3 + static_cast<double> (time.tv_nsec) * 1.0e-6;
}
#endif
} // namespace

TEST_CASE ("T-215 AC2 the measured time contains work, sleep and waiting for a lock", "[support][timing]")
{
    const OwnTime ownTime;
    SECTION ("work")
    {
        const auto wallStart = std::chrono::steady_clock::now();
        const auto span = ownTime.start();
        computeFor (span, 60.0);
        CHECK (span.milliseconds() >= 60.0);
        CHECK (std::chrono::steady_clock::now() - wallStart < std::chrono::seconds (10)); // the clock runs
    }
    SECTION ("sleep")
    {
        const auto span = ownTime.start();
        std::this_thread::sleep_for (std::chrono::milliseconds (60));
        CHECK (span.milliseconds() >= 60.0);
    }
    SECTION ("a lock that another thread holds")
    {
        std::mutex mutex;
        std::promise<void> locked;
        std::thread other (
            [&]
            {
                const std::scoped_lock lock (mutex);
                locked.set_value();
                std::this_thread::sleep_for (std::chrono::milliseconds (100));
            });
        locked.get_future().wait();
        const auto span = ownTime.start();
        {
            const std::scoped_lock lock (mutex);
        }
        const auto waited = span.milliseconds();
        other.join();
        CHECK (waited >= 20.0); // 100 ms minus the start of this span
    }
}

#if JUCE_LINUX
TEST_CASE ("T-215 AC2 on a busy core only the wait for the core is left out, on Linux", "[support][timing]")
{
    const SharedCore sharedCore;
    const OwnTime ownTime;
    SECTION ("work, also after the thread has slept")
    {
        const auto span = ownTime.start();
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
        const auto cpuStart = threadCpuMilliseconds();
        while (threadCpuMilliseconds() - cpuStart < 100.0)
        {
        }
        const auto own = span.milliseconds();
        const auto wall = span.wallMilliseconds();
        INFO ("own time " << own << " ms, wall time " << wall << " ms");
        CHECK (own >= 101.0);
        CHECK (own < 101.0 + 0.5 * (wall - 101.0)); // the other thread had the core for about 100 ms
    }
    SECTION ("sleep")
    {
        const auto span = ownTime.start();
        std::this_thread::sleep_for (std::chrono::milliseconds (60));
        CHECK (span.milliseconds() >= 60.0);
    }
    SECTION ("a thread that this one waits for and that has no core itself")
    {
        const auto span = ownTime.start();
        double cpu = 0.0;
        double wall = 0.0;
        std::thread worker (
            [&]
            {
                const auto start = std::chrono::steady_clock::now();
                const auto cpuStart = threadCpuMilliseconds();
                while ((cpu = threadCpuMilliseconds() - cpuStart) < 50.0)
                {
                }
                wall = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
            });
        worker.join();
        const auto own = span.milliseconds();
        INFO ("own time " << own << " ms, the worker needed " << wall << " ms, " << cpu << " ms of them computing");
        CHECK (wall > cpu + 10.0);
        CHECK (own >= 0.9 * wall); // this thread can be ready to run for a moment while the worker starts
    }
    SECTION ("a system call that waits for a file")
    {
        const vibe::test::TempDir dir;
        const auto path = dir.file ("locked").getFullPathName();
        const auto held = ::open (path.toRawUTF8(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        const auto wanted = ::open (path.toRawUTF8(), O_RDWR | O_CLOEXEC);
        REQUIRE (::flock (held, LOCK_EX) == 0);
        const auto span = ownTime.start();
        std::thread holder (
            [held]
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (60));
                ::close (held);
            });
        CHECK (::flock (wanted, LOCK_EX) == 0);
        CHECK (span.milliseconds() >= 60.0);
        holder.join();
        ::close (wanted);
    }
}
#endif
