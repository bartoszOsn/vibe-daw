#include "support/OwnTime.h"

#include <catch2/catch_test_macros.hpp>

#if JUCE_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif JUCE_LINUX
#include <array>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace vibe::test
{
OwnTime::OwnTime()
{
#if JUCE_WINDOWS
    priorityBefore = ::GetThreadPriority (::GetCurrentThread());
    REQUIRE (::SetThreadPriority (::GetCurrentThread(), THREAD_PRIORITY_HIGHEST));
#elif JUCE_LINUX
    schedstat = ::open ("/proc/thread-self/schedstat", O_RDONLY | O_CLOEXEC);
#endif
}

OwnTime::~OwnTime()
{
#if JUCE_WINDOWS
    ::SetThreadPriority (::GetCurrentThread(), priorityBefore);
#elif JUCE_LINUX
    if (schedstat >= 0)
        ::close (schedstat);
#endif
}

std::chrono::nanoseconds OwnTime::coreWait() const
{
#if JUCE_LINUX
    // "<time on a core> <time ready to run without a core> <time slices>", in nanoseconds since the thread started.
    std::array<char, 128> text{};
    if (schedstat >= 0 && ::pread (schedstat, text.data(), text.size() - 1, 0) > 0)
    {
        char* second = nullptr;
        std::strtoll (text.data(), &second, 10);
        return std::chrono::nanoseconds (std::strtoll (second, nullptr, 10));
    }
#endif
    return {};
}

OwnTime::Reading OwnTime::now() const
{
    // Both values must belong to the same moment, so read again if the thread lost its core in between.
    Reading reading;
    auto waitedBefore = coreWait();
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        reading.wall = std::chrono::steady_clock::now();
        reading.coreWait = coreWait();
        if (reading.coreWait == waitedBefore)
            break;
        waitedBefore = reading.coreWait;
    }
    return reading;
}

OwnTime::Span::Span (const OwnTime& ownTimeToUse)
    : ownTime (ownTimeToUse)
    , start (ownTimeToUse.now())
{
}

double OwnTime::Span::milliseconds() const
{
    const auto end = ownTime.now();
    return std::chrono::duration<double, std::milli> ((end.wall - start.wall) - (end.coreWait - start.coreWait))
        .count();
}

double OwnTime::Span::wallMilliseconds() const
{
    return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start.wall).count();
}
} // namespace vibe::test
