// T-215: message loops that run inside a message, as live.getData, renders and analysis commands use them.

#include "support/TestEngine.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <numeric>
#include <vector>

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
    // Unpatched, JUCE's message loops on Windows and macOS keep the timer message back until the timer thread gives up
    // on it (300 ms).
    CHECK (ticksInside >= 3);
}

TEST_CASE ("T-215 AC1 messages keep their order when some of them run a message loop", "[engine][messages]")
{
    const vibe::test::TestEngine testEngine;
    vibe::test::pumpMessageLoop (50);

    std::vector<int> begun;
    for (int i = 0; i < 20; ++i)
        juce::MessageManager::callAsync (
            [&, i]
            {
                begun.push_back (i);
                if (i % 6 == 0)
                    vibe::test::pumpMessageLoop (20);
            });
    for (int i = 0; i < 1000 && begun.size() < 20; ++i)
        vibe::test::pumpMessageLoop (5);
    std::vector<int> expected (20);
    std::iota (expected.begin(), expected.end(), 0);
    CHECK (begun == expected);
}

#if JUCE_WINDOWS
TEST_CASE ("T-215 AC1 one pass of the Windows message loop delivers all messages that were waiting",
           "[engine][messages]")
{
    // The server lets others in between the parts of a batch with a loop of 1 ms (RpcServer::runInterlude); what waited
    // then must be delivered there, however long each message takes, and in order.
    const vibe::test::TestEngine testEngine;
    vibe::test::pumpMessageLoop (50);

    std::vector<int> delivered;
    for (int i = 0; i < 10; ++i)
        juce::MessageManager::callAsync (
            [&, i]
            {
                delivered.push_back (i);
                juce::Thread::sleep (5);
            });
    juce::MessageManager::getInstance()->runDispatchLoopUntil (1);
    const auto inOnePass = delivered;
    for (int i = 0; i < 1000 && delivered.size() < 10; ++i)
        vibe::test::pumpMessageLoop (5);
    CHECK (inOnePass == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9});
}
#endif
