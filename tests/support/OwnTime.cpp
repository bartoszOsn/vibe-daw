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
#include <ctime>
#include <sys/resource.h>
#endif

namespace vibe::test
{
namespace
{
#if JUCE_LINUX
double threadCpuMilliseconds()
{
    timespec time{};
    ::clock_gettime (CLOCK_THREAD_CPUTIME_ID, &time);
    return static_cast<double> (time.tv_sec) * 1.0e3 + static_cast<double> (time.tv_nsec) * 1.0e-6;
}

long threadWaits()
{
    rusage usage{};
    ::getrusage (RUSAGE_THREAD, &usage);
    return usage.ru_nvcsw;
}
#endif
} // namespace

OwnTime::OwnTime()
{
#if JUCE_WINDOWS
    priorityBefore = ::GetThreadPriority (::GetCurrentThread());
    REQUIRE (::SetThreadPriority (::GetCurrentThread(), THREAD_PRIORITY_HIGHEST));
#endif
}

OwnTime::~OwnTime()
{
#if JUCE_WINDOWS
    ::SetThreadPriority (::GetCurrentThread(), priorityBefore);
#endif
}

OwnTime::Span::Span (const OwnTime&)
    : start (std::chrono::steady_clock::now())
{
#if JUCE_LINUX
    waits = threadWaits();
    cpuMilliseconds = threadCpuMilliseconds();
#endif
}

double OwnTime::Span::milliseconds() const
{
#if JUCE_LINUX
    if (const auto cpu = threadCpuMilliseconds() - cpuMilliseconds; threadWaits() == waits)
        return cpu;
#endif
    return wallMilliseconds();
}

double OwnTime::Span::wallMilliseconds() const
{
    return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
}
} // namespace vibe::test
