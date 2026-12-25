// T-221 AC3: warnings and errors of the engine for the console of the page (staging app). The page's part is tested by
// Playwright (ui/e2e/nativeBridge.spec.ts), the way through a real WebView by --smoke-test=devtools.

#include "support/TestEngine.h"
#include "vibe/app/EngineLogForwarder.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace vibe::app;
using Level = EngineLogEntry::Level;

namespace
{
/** What a page would have got. */
struct Page
{
    struct Line
    {
        std::string level, text;
        int repeats = 0;
    };
    std::vector<Line> lines;
    int dropped = 0;
    int payloads = 0;
    std::size_t largestPayload = 0;

    EngineLogForwarder::Sink sink()
    {
        return [this] (const juce::var& payload)
        {
            ++payloads;
            const auto* entries = payload["entries"].getArray();
            REQUIRE (entries != nullptr);
            for (const auto& entry : *entries)
                lines.push_back ({entry["level"].toString().toStdString(), entry["text"].toString().toStdString(),
                                  static_cast<int> (entry["repeats"])});
            largestPayload = std::max (largestPayload, static_cast<std::size_t> (entries->size()));
            dropped += static_cast<int> (payload["dropped"]);
        };
    }
};

double millisecondsSince (std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
}
} // namespace

TEST_CASE ("T-221 AC3 warnings and errors in the log are told from information", "[app][enginelog]")
{
    const auto check = [] (const char* line, Level level, const char* text)
    {
        INFO (line);
        const auto entry = classifyEngineLogLine (line);
        REQUIRE (entry.has_value());
        CHECK (entry->level == level);
        CHECK (entry->text == text);
    };
    check ("*** ERROR: Failed to open MIDI output X", Level::error, "Failed to open MIDI output X");
    check ("Vibe DAW: autosave failed: disk full", Level::error, "autosave failed: disk full");
    check ("Vibe DAW: warning: slow", Level::warning, "slow");
    check ("  ** Plugin crashed: X", Level::warning, "Plugin crashed: X");
    check ("JUCE Assertion failure in a.cpp:1", Level::error, "JUCE Assertion failure in a.cpp:1");
    CHECK_FALSE (classifyEngineLogLine ("Rebuilding Wave Device List...").has_value());
    CHECK_FALSE (classifyEngineLogLine ("").has_value());
}

TEST_CASE ("T-221 AC3 errors logged on any thread reach the page within a second, also those from before it loaded",
           "[app][enginelog]")
{
    const juce::ScopedJuceInitialiser_GUI juce;
    auto* const loggerBefore = juce::Logger::getCurrentLogger();
    Page page;
    {
        EngineLogForwarder log (page.sink());
        log.install();
        std::thread ([] { juce::Logger::writeToLog ("*** ERROR: early"); }).join();
        juce::Logger::writeToLog ("Opening device");
        vibe::test::pumpMessageLoop (300);
        CHECK (page.lines.empty());

        log.pageLoaded();
        REQUIRE (page.lines.size() == 1);
        CHECK (page.lines[0].level == "error");
        CHECK (page.lines[0].text == "early");

        std::thread ([] { juce::Logger::writeToLog ("Vibe DAW: warning: late"); }).join();
        const auto start = std::chrono::steady_clock::now();
        while (page.lines.size() < 2 && millisecondsSince (start) < 5000)
            vibe::test::pumpMessageLoop (10);
        CHECK (millisecondsSince (start) < 1000);
        REQUIRE (page.lines.size() == 2);
        CHECK (page.lines[1].level == "warning");
        CHECK (page.lines[1].text == "late");

        // A reload empties the console: it gets everything again.
        log.pageLoaded();
        REQUIRE (page.lines.size() == 4);
        CHECK (page.lines[2].text == "early");
    }
    CHECK (juce::Logger::getCurrentLogger() == loggerBefore);
}

TEST_CASE ("T-221 AC3 a flood of errors does not slow down the app", "[app][enginelog]")
{
    const juce::ScopedJuceInitialiser_GUI juce;
    Page page;
    EngineLogForwarder log (page.sink());
    log.pageLoaded();

    constexpr int perThread = 50000;
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    for (int thread = 0; thread < 2; ++thread)
        threads.emplace_back (
            [&log, thread]
            {
                for (int i = 0; i < perThread; ++i)
                    log.add (Level::error, "flood " + juce::String (thread) + " " + juce::String (i));
            });
    for (auto& thread : threads)
        thread.join();
    CHECK (millisecondsSince (start) < 5000); // 100000 messages; about 0.1 s without other load

    for (int i = 0; i < 20; ++i)
        log.flush();
    CHECK (page.largestPayload == EngineLogForwarder::maxPerFlush);
    CHECK (page.lines.size() == EngineLogForwarder::maxKept);
    CHECK (page.payloads <= static_cast<int> (EngineLogForwarder::maxKept / EngineLogForwarder::maxPerFlush) + 1);
    CHECK (page.dropped == 2 * perThread - static_cast<int> (EngineLogForwarder::maxKept));

    // The same message again and again is one line; a very long one is cut.
    page.lines.clear();
    for (int i = 0; i < 1000; ++i)
        log.add (Level::warning, "again");
    log.add (Level::error, juce::String::repeatedString ("x", 100000));
    log.flush();
    REQUIRE (page.lines.size() == 2);
    CHECK (page.lines[0].repeats == 999);
    CHECK (page.lines[1].text.size() == static_cast<std::size_t> (EngineLogForwarder::maxTextLength));
}

TEST_CASE ("T-221 AC3 a command that fails inside the engine is in the console, a wrong request is not",
           "[app][enginelog]")
{
    using vibe::commands::CommandSpec;
    vibe::test::TestEngine testEngine;
    vibe::commands::CommandDispatcher dispatcher (testEngine.engine());
    REQUIRE (
        dispatcher.registerCustomCommand (CommandSpec{"test.broken", false, vibe::commands::ProjectRequirement::none},
                                          [] (vibe::commands::CommandContext&, const nlohmann::json&) -> nlohmann::json
                                          { throw std::runtime_error ("out of order"); }));

    Page page;
    EngineLogForwarder log (page.sink());
    log.install();
    log.pageLoaded();
    CHECK_FALSE (dispatcher.dispatch ("test.unknown").ok());
    CHECK_FALSE (dispatcher.dispatch ("track.create", {{"kind", "none"}}).ok());
    CHECK_FALSE (dispatcher.dispatch ("test.broken").ok());
    log.flush();
    REQUIRE (page.lines.size() == 1);
    CHECK (page.lines[0].level == "error");
    CHECK (page.lines[0].text == "test.broken: test.broken failed: out of order");
}
