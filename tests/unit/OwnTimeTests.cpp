// T-215 AC2: the time measurement of the tests with a limit per command still counts all that the engine does.

#include "support/OwnTime.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <future>
#include <mutex>
#include <thread>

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
