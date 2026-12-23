// T-114: JUCE's Linux event loop collects the callbacks of every ready file descriptor and then calls them in turn.
// Unpatched it also called a callback that an earlier one in the same batch had unregistered. JUCE's VST3 host
// (RunLoop) registers such callbacks capturing a shared object that is freed when the last VST3 instance goes, so
// destroying the last plugin from the message-queue callback while the plugin's descriptor was ready ran a callback
// on freed memory (the e2e tests' shared engine crashed or hung). cmake/Dependencies.cmake patches the loop so a
// callback runs only while it is still registered. Linux only (the code is Linux-only).

#include "support/TestEngine.h"

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#if JUCE_LINUX
#include <unistd.h>

#include <array>
#include <functional>
#include <utility>

extern "C" int vibeJuceLinuxEventLoopPatched();

using vibe::test::pumpMessageLoop;

namespace
{
/** A pipe whose read end is registered with the JUCE event loop; unregisters and closes itself. */
struct ReadablePipe
{
    std::array<int, 2> fds{-1, -1};
    bool registered = false;

    ReadablePipe() { REQUIRE (::pipe (fds.data()) == 0); }
    ~ReadablePipe()
    {
        unregister();
        ::close (fds[0]);
        ::close (fds[1]);
    }
    ReadablePipe (const ReadablePipe&) = delete;
    ReadablePipe& operator= (const ReadablePipe&) = delete;

    [[nodiscard]] int readEnd() const { return fds[0]; }

    void makeReadable() const
    {
        const char byte = 1;
        REQUIRE (::write (fds[1], &byte, 1) == 1);
    }

    void drain() const
    {
        char byte = 0;
        [[maybe_unused]] const auto n = ::read (fds[0], &byte, 1);
    }

    void registerCallback (std::function<void (int)> callback)
    {
        juce::LinuxEventLoop::registerFdCallback (readEnd(), std::move (callback));
        registered = true;
    }

    void unregister()
    {
        if (std::exchange (registered, false))
            juce::LinuxEventLoop::unregisterFdCallback (readEnd());
    }
};
} // namespace

TEST_CASE ("T-114 the patched JUCE Linux event loop is the one compiled in", "[juce][eventloop]")
{
    CHECK (vibeJuceLinuxEventLoopPatched() == 1);
}

TEST_CASE ("T-114 a descriptor callback unregistered by an earlier callback of the same batch is not called",
           "[juce][eventloop]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit; // JUCE's Linux run loop
    // Both descriptors are ready before the loop polls, so one dispatch collects both callbacks; the pipe created
    // first has the lower descriptor and its callback runs first (the loop keeps descriptors sorted).
    ReadablePipe first;
    ReadablePipe second;
    REQUIRE (first.readEnd() < second.readEnd());

    int firstCalls = 0;
    int secondCalls = 0;
    first.registerCallback (
        [&] (int)
        {
            ++firstCalls;
            first.drain();
            second.unregister(); // like ~RunLoop::Impl when the last VST3 instance is destroyed
        });
    second.registerCallback (
        [&] (int)
        {
            ++secondCalls;
            second.drain();
        });

    first.makeReadable();
    second.makeReadable();
    pumpMessageLoop (100);

    CHECK (firstCalls == 1);
    CHECK (secondCalls == 0);
}

TEST_CASE ("T-114 descriptor callbacks that stay registered are all called in the same batch", "[juce][eventloop]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    ReadablePipe first;
    ReadablePipe second;
    int firstCalls = 0;
    int secondCalls = 0;
    first.registerCallback (
        [&] (int)
        {
            ++firstCalls;
            first.drain();
        });
    second.registerCallback (
        [&] (int)
        {
            ++secondCalls;
            second.drain();
        });

    first.makeReadable();
    second.makeReadable();
    pumpMessageLoop (100);

    CHECK (firstCalls == 1);
    CHECK (secondCalls == 1);
}
#endif
