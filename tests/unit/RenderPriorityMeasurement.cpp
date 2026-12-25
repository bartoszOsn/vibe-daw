#include "support/ResponsivenessRig.h"
#include "vibe/analysis/AnalysisRender.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using vibe::test::Clock;
using vibe::test::json;
using vibe::test::Rig;

// Temporary (removed after one CI run): how long the same analysis takes with the priority that renders had and with
// the one they have now, alone and beside as many busy threads as there are processors. Fails so that ctest prints it.
TEST_CASE ("T-213 measurement of the priority of renders", "[analysis][testdevices]")
{
    class Render final : public juce::Thread
    {
    public:
        explicit Render (vibe::analysis::AnalysisRender& renderToRun)
            : juce::Thread ("measured render")
            , render (renderToRun)
        {
        }
        ~Render() override { stopThread (-1); }
        void run() override
        {
            try
            {
                ok = render.run (vibe::TaskControl (cancelled)).ok();
            }
            catch (const vibe::TaskCancelled&)
            {
            }
#if JUCE_WINDOWS
            FILETIME created, ended, kernel, user;
            GetThreadTimes (GetCurrentThread(), &created, &ended, &kernel, &user);
            const auto seconds = [] (FILETIME time)
            { return (static_cast<double> (time.dwHighDateTime) * 4294967296.0 + time.dwLowDateTime) * 1.0e-7; };
            processorSeconds = seconds (kernel) + seconds (user);
#endif
            finished = true;
        }
        vibe::analysis::AnalysisRender& render;
        std::atomic<bool> cancelled{false};
        std::atomic<bool> finished{false};
        bool ok = false;
        double processorSeconds = -1.0;
    };

    Rig rig;
    rig.addSine();
    for (int i = 0; i < 8; ++i)
    {
        const auto clip = rig.midiClip (rig.track ("midi"), 0.0);
        auto notes = json::array();
        for (int n = 0; n < 8; ++n)
            notes.push_back ({{"pitch", 48 + n}, {"start", n * 0.5}, {"length", 0.5}, {"velocity", 20}});
        rig.run ("notes.add", {{"clipId", clip}, {"notes", notes}});
    }
    std::string table = "processors: " + std::to_string (juce::SystemStats::getNumCpus()) + "\n";
    for (const bool besideOthers : {false, true})
        for (const auto priority : {juce::Thread::Priority::low, juce::Thread::Priority::normal})
        {
            std::atomic<bool> busy{besideOthers};
            std::vector<std::thread> others;
            for (int i = 0; besideOthers && i < juce::SystemStats::getNumCpus(); ++i)
                others.emplace_back (
                    [&busy]
                    {
                        while (busy.load())
                        {
                        }
                    });
            vibe::analysis::AnalysisRender analysis (*rig.dispatcher.context().project(),
                                                     vibe::analysis::AnalysisTarget::master(), 0.0, 32.0, {});
            Render render (analysis);
            const auto start = Clock::now();
            const bool started = render.startThread (priority);
            (void)rig.pumpUntil ([&] { return render.finished.load(); }, std::chrono::seconds (22));
            render.cancelled = true;
            (void)rig.pumpUntil ([&] { return render.finished.load(); }, std::chrono::seconds (5));
            const auto took = std::chrono::duration<double, std::milli> (Clock::now() - start).count();
            busy = false;
            for (auto& thread : others)
                thread.join();
            render.stopThread (-1);
            table += std::string (besideOthers ? "beside busy threads" : "alone") + ", " +
                     (priority == juce::Thread::Priority::low ? "low" : "normal") + ": " +
                     (render.ok ? "done" : "NOT done") + " after " + std::to_string (took) + " ms, processor time " +
                     std::to_string (render.processorSeconds) + " s" + (started ? "" : " (not started)") + "\n";
        }
#if JUCE_WINDOWS
    FAIL (table);
#else
    WARN (table);
#endif
}
