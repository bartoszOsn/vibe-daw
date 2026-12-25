#pragma once
// TEMPORARY (T-215 measurement), removed before the task ends.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if JUCE_WINDOWS || defined(_WIN32)
extern "C" __declspec (dllimport) int __stdcall QueryThreadCycleTime (void*, unsigned long long*);
extern "C" __declspec (dllimport) void* __stdcall GetCurrentThread();
extern "C" __declspec (dllimport) int __stdcall SetThreadPriority (void*, int);
#else
#include <sys/resource.h>
#include <time.h>
#endif

namespace vibe::trace
{
/** CPU time (ms) and context switches (Linux) of the calling thread so far. */
struct Usage
{
    double cpuMs = 0;
    long waits = 0, preempted = 0;
};
inline double rawCycles()
{
#if defined(_WIN32)
    unsigned long long cycles = 0;
    QueryThreadCycleTime (GetCurrentThread(), &cycles);
    return static_cast<double> (cycles);
#else
    return 0;
#endif
}
inline Usage usage()
{
    Usage result;
#if defined(_WIN32)
    static const double cyclesPerMs = []
    {
        double best = 0; // the highest rate of a few busy spins: one of them is not interrupted
        for (int i = 0; i < 20; ++i)
        {
            const auto start = std::chrono::steady_clock::now();
            const auto cycles = rawCycles();
            while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds (2)) {}
            const auto ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
            best = std::max (best, (rawCycles() - cycles) / ms);
        }
        return best;
    }();
    result.cpuMs = rawCycles() / cyclesPerMs;
#else
    timespec cpu{};
    clock_gettime (CLOCK_THREAD_CPUTIME_ID, &cpu);
    result.cpuMs = static_cast<double> (cpu.tv_sec) * 1e3 + static_cast<double> (cpu.tv_nsec) / 1e6;
    rusage switches{};
    getrusage (RUSAGE_THREAD, &switches);
    result.waits = switches.ru_nvcsw;
    result.preempted = switches.ru_nivcsw;
#endif
    return result;
}
inline std::string since (const Usage& before)
{
    const auto now = usage();
    char text[120];
    std::snprintf (text, sizeof text, " cpu %.1f ms waits %ld preempted %ld", now.cpuMs - before.cpuMs,
                   now.waits - before.waits, now.preempted - before.preempted);
    return text;
}
inline bool highPriorityWanted()
{
    return std::getenv ("VIBE_T215_HIGH") != nullptr;
}
inline void setHighPriority ([[maybe_unused]] bool high)
{
#if defined(_WIN32)
    SetThreadPriority (GetCurrentThread(), high ? 2 : 0);
#endif
}

struct Event
{
    const char* name;
    std::chrono::steady_clock::time_point at;
    std::size_t thread;
};
struct Log
{
    std::mutex mutex;
    std::vector<Event> events;
};
inline Log& log()
{
    static Log instance;
    return instance;
}
inline void mark (const char* name)
{
    const auto now = std::chrono::steady_clock::now();
    const auto thread = std::hash<std::thread::id>{}(std::this_thread::get_id()) % 100000;
    const std::scoped_lock lock (log().mutex);
    if (log().events.size() < 500000)
        log().events.push_back ({name, now, thread});
}
/** The events from `from` to `to`, in milliseconds after `from`; '*' marks the calling thread. */
inline std::string dump (std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to)
{
    const auto self = std::hash<std::thread::id>{}(std::this_thread::get_id()) % 100000;
    std::string text;
    const std::scoped_lock lock (log().mutex);
    for (const auto& event : log().events)
        if (event.at >= from && event.at <= to)
        {
            char line[200];
            std::snprintf (line, sizeof line, " | %s%s@%zu +%.1f", event.thread == self ? "*" : "", event.name,
                           event.thread, std::chrono::duration<double, std::milli> (event.at - from).count());
            text += line;
        }
    return text;
}
/** Two reference threads: one only sleeps 1 ms, one overwrites 4 KB of a file. Their longest gaps show machine stalls. */
class Reference
{
public:
    explicit Reference (std::string path)
        : cpu ([this] { run ("cpu-gap", [] {}); })
        , disk (
              [this, path]
              {
                  auto* file = std::fopen (path.c_str(), "wb+");
                  char block[4096] = {};
                  run ("disk-gap",
                       [&]
                       {
                           std::fwrite (block, 1, sizeof block, file);
                           std::fflush (file);
                       });
                  std::fclose (file);
              })
    {
    }
    ~Reference()
    {
        stop = true;
        cpu.join();
        disk.join();
    }
    double longestCpuGap = 0, longestDiskGap = 0;

private:
    template <typename F>
    void run (const char* name, F work)
    {
        auto& longest = name[0] == 'c' ? longestCpuGap : longestDiskGap;
        while (! stop)
        {
            const auto start = std::chrono::steady_clock::now();
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
            const auto woken = std::chrono::steady_clock::now();
            work();
            const auto end = std::chrono::steady_clock::now();
            const auto gap = std::chrono::duration<double, std::milli> (name[0] == 'c' ? woken - start : end - woken).count();
            longest = std::max (longest, gap);
            if (gap > 25.0)
                mark (name);
        }
    }
    std::atomic<bool> stop{false};
    std::thread cpu, disk;
};
} // namespace vibe::trace
