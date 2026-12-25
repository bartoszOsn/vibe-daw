// T-215: message loops that run inside a message, as live.getData, renders and analysis commands use them.

#include "support/TestEngine.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>

TEST_CASE ("T-215 AC1 a message loop inside a message delivers the messages posted before it started",
           "[engine][messages]")
{
    using Clock = std::chrono::steady_clock;
    const vibe::test::TestEngine testEngine;

    /** Both are posted before the message loop runs, as an RPC request and a timer tick often are. */
    bool secondDelivered = false;
    bool deliveredInside = false;
    bool firstEnded = false;
    int ticksInside = 0;
    struct Ticker final : juce::Timer
    {
        explicit Ticker (int& ticksToCount)
            : ticks (ticksToCount)
        {
            startTimer (10);
        }
        void timerCallback() override { ++ticks; }
        int& ticks;
    };
    int ticks = 0;
    const Ticker ticker (ticks);
    juce::MessageManager::callAsync (
        [&]
        {
            const auto before = ticks;
            const auto end = Clock::now() + std::chrono::milliseconds (250);
            while (Clock::now() < end)
                vibe::test::pumpMessageLoop (5);
            deliveredInside = secondDelivered;
            ticksInside = ticks - before;
            firstEnded = true;
        });
    juce::MessageManager::callAsync ([&] { secondDelivered = true; });
    juce::Thread::sleep (50); // the timer thread posts its message behind these two

    for (int i = 0; i < 1000 && !(firstEnded && secondDelivered); ++i)
        vibe::test::pumpMessageLoop (5);
    REQUIRE (firstEnded);
    CHECK (deliveredInside);
    // Unpatched, JUCE's Windows message loop keeps the timer message back until its timer thread gives up on it (300 ms).
    CHECK (ticksInside >= 3);
}
