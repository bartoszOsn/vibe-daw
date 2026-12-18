// Makes JUCE assertion failures (jassert / jassertfalse) fail the test binary.
//
// In Debug builds the engine compiles JUCE with JUCE_LOG_ASSERTIONS=1, so every failed jassert calls
// juce::logAssertion(), which writes "JUCE Assertion failure in <file>:<line>" through juce::Logger.
// This listener installs a Logger for the whole test run that aborts on such a message. Each Catch2
// test case runs as its own CTest test, so the abort fails exactly the test that hit the assertion.
// Release builds compile jassert out, so this listener is then inert.

#include <juce_core/juce_core.h>

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <cstdio>
#include <cstdlib>

#if defined(_MSC_VER)
    #include <crtdbg.h>
#endif

namespace
{
class FailOnAssertionLogger final : public juce::Logger
{
public:
    void logMessage (const juce::String& message) override
    {
        std::fprintf (stderr, "%s\n", message.toRawUTF8());

        if (message.startsWith ("JUCE Assertion failure"))
        {
            std::fprintf (stderr, "Aborting test: a JUCE assertion failed (see the line above)\n");
            std::fflush (stderr);
            std::abort();
        }
    }
};

/** On MSVC, std::abort() and CRT assertions show a modal dialog in Debug builds, which would hang a
    headless CI run. Route them to stderr and terminate without a dialog instead. */
void disableCrtDialogs()
{
#if defined(_MSC_VER)
    _set_abort_behavior (0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    for (const int reportType : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT})
    {
        _CrtSetReportMode (reportType, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
        _CrtSetReportFile (reportType, _CRTDBG_FILE_STDERR);
    }
#endif
}

class JuceAssertionListener final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting (const Catch::TestRunInfo&) override
    {
        disableCrtDialogs();
        juce::Logger::setCurrentLogger (&logger);
    }
    void testRunEnded (const Catch::TestRunStats&) override { juce::Logger::setCurrentLogger (nullptr); }

private:
    FailOnAssertionLogger logger;
};
} // namespace

CATCH_REGISTER_LISTENER (JuceAssertionListener)
