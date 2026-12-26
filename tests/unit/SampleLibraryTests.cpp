// T-148: the user's sample folders (samples.*): background index, folder tree, search with paging, rescan.
// AC1: 5,000 files are indexed without blocking commands for more than 50 ms; a search answers in under 100 ms.
// AC2: added and removed files appear after a rescan; the folders survive an engine restart.
// AC3: Unicode names and an unreadable or missing folder work.
// T-200 AC1: a faster search finds the same.
// Each finding of the review has a test below (limits, scan places, spelling of paths, Unicode forms).
// The RPC-level versions (a real vibe-engine process) are in tests/rpc/test_samples.py.

#include "support/AudioFixtures.h"
#include "support/OwnTime.h"
#include "support/TestEngine.h"
#include "vibe/SettingsFile.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/samples/SampleLibrary.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if JUCE_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if JUCE_LINUX
#include <linux/capability.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

using nlohmann::json;
using vibe::commands::AccessLevel;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::OwnTime;
using vibe::test::TempDir;
using vibe::test::TestEngine;
using vibe::test::writeSineWav;
namespace fs = std::filesystem;

namespace
{
std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

juce::String utf8 (const char* text)
{
    return juce::String::fromUTF8 (text);
}

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump().substr (0, 2000));
    REQUIRE (result.ok());
    return result.value();
}

void checkError (CommandDispatcher& dispatcher, std::string_view method, const json& params, ErrorCode code,
                 const std::string& path)
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == code);
    CHECK (result.error().data.at ("path") == path);
}

/** Waits until no folder is being scanned and returns samples.getFolders. */
json waitForScan (CommandDispatcher& dispatcher)
{
    for (int i = 0; i < 6000; ++i)
    {
        auto folders = call (dispatcher, "samples.getFolders");
        if (folders.at ("scanning") == false)
            return folders;
        juce::Thread::sleep (5);
    }
    FAIL ("the scan did not finish within 30 s");
    return {};
}

json addAndScan (CommandDispatcher& dispatcher, const juce::File& folder)
{
    call (dispatcher, "samples.addFolder", {{"path", pathOf (folder)}});
    return waitForScan (dispatcher);
}

std::vector<std::string> names (const json& items)
{
    std::vector<std::string> result;
    for (const auto& item : items)
        result.push_back (item.at ("name").get<std::string>());
    return result;
}

std::vector<std::string> search (CommandDispatcher& dispatcher, const json& params = json::object())
{
    return names (call (dispatcher, "samples.search", params).at ("files"));
}

using Names = std::vector<std::string>;

/** Writes a tiny WAV (10 ms), creating its folder. */
void writeSample (const juce::File& file, double seconds = 0.01)
{
    REQUIRE (file.getParentDirectory().createDirectory().wasOk());
    REQUIRE (writeSineWav (file, seconds));
}

/** A scan hook that blocks the scan thread until release(): a drive that hangs. The hook owns `State`, so a test can
    wait until a scan thread that was left behind has ended. */
class HangingDrive
{
public:
    void install (CommandDispatcher& dispatcher, const juce::File& folder) const
    {
        dispatcher.context().sampleLibrary().readHookForTests =
            [shared = state, blocked = fs::path (pathOf (folder))] (const fs::path& path)
        {
            if (path != blocked)
                return;
            std::unique_lock lock (shared->mutex);
            shared->waiting = true;
            shared->changed.notify_all();
            shared->changed.wait (lock, [&] { return shared->released; });
        };
    }

    void waitUntilHanging() const
    {
        std::unique_lock lock (state->mutex);
        REQUIRE (state->changed.wait_for (lock, std::chrono::seconds (30), [this] { return state->waiting; }));
    }

    void release() const
    {
        const std::scoped_lock lock (state->mutex);
        state->released = true;
        state->changed.notify_all();
    }

    /** True once no scan thread (and no library) holds the hook any more. */
    [[nodiscard]] bool forgotten() const
    {
        for (int i = 0; i < 6000 && state.use_count() > 1; ++i)
            juce::Thread::sleep (5);
        return state.use_count() == 1;
    }

private:
    struct State
    {
        std::mutex mutex;
        std::condition_variable changed;
        bool waiting = false;
        bool released = false;
    };
    std::shared_ptr<State> state = std::make_shared<State>();
};

double elapsedMs (std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
}

#if !JUCE_WINDOWS
/** Makes a folder unreadable while it exists. Root ignores file modes, so on Linux this thread (and the scan threads
    it starts) also gives up the capabilities that allow that. */
class Unreadable
{
public:
    explicit Unreadable (const juce::File& folder)
        : path (pathOf (folder))
    {
#if JUCE_LINUX
        header.version = _LINUX_CAPABILITY_VERSION_3;
        header.pid = 0;
        REQUIRE (syscall (SYS_capget, &header, before) == 0);
        __user_cap_data_struct reduced[2] = {before[0], before[1]};
        reduced[0].effective &= ~((1u << CAP_DAC_OVERRIDE) | (1u << CAP_DAC_READ_SEARCH));
        REQUIRE (syscall (SYS_capset, &header, reduced) == 0);
#endif
        fs::permissions (path, fs::perms::none);
    }

    ~Unreadable()
    {
        std::error_code error;
        fs::permissions (path, fs::perms::owner_all, error);
#if JUCE_LINUX
        syscall (SYS_capset, &header, before);
#endif
    }

    Unreadable (const Unreadable&) = delete;
    Unreadable& operator= (const Unreadable&) = delete;

private:
    const fs::path path;
#if JUCE_LINUX
    __user_cap_header_struct header{};
    __user_cap_data_struct before[2]{};
#endif
};
#endif
} // namespace

TEST_CASE ("T-148 AC1 5,000 files are indexed without blocking commands for 50 ms and a search takes under 100 ms",
           "[samples][timing]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;

    // 100 folders of 50 tiny WAVs: one WAV written by JUCE, copied as bytes.
    writeSample (samples.file ("template.wav"));
    juce::MemoryBlock wav;
    REQUIRE (samples.file ("template.wav").loadFileAsData (wav));
    REQUIRE (samples.file ("template.wav").deleteFile());
    for (int i = 0; i < 5000; ++i)
    {
        const auto folder =
            samples.file ("Pack " + juce::String (i % 10)).getChildFile ("Kit " + juce::String (i / 10 % 10));
        if (i < 100)
            REQUIRE (folder.createDirectory().wasOk());
        REQUIRE (folder.getChildFile ("Kick " + juce::String (i).paddedLeft ('0', 4) + ".wav")
                     .replaceWithData (wav.getData(), wav.getSize()));
    }

    const OwnTime ownTime; // T-215: not the time in which other programs have the CPU
    double slowest = 0.0;
    double slowestWall = 0.0;
    int calls = 0;
    const auto timed = [&] (std::string_view method, const json& params = json::object())
    {
        const auto span = ownTime.start();
        const auto result = dispatcher.dispatch (method, params);
        slowest = std::max (slowest, span.milliseconds());
        slowestWall = std::max (slowestWall, span.wallMilliseconds());
        ++calls;
        REQUIRE (result.ok());
        return result.value();
    };

    const auto start = std::chrono::steady_clock::now();
    auto folders = timed ("samples.addFolder", {{"path", pathOf (samples.path())}});
    CHECK (folders.at ("scanning") == true);
    while (folders.at ("scanning") == true && elapsedMs (start) < 60000.0)
    {
        timed ("settings.get");
        timed ("samples.search", {{"query", "kick"}});
        folders = timed ("samples.getFolders");
        juce::Thread::sleep (1);
    }
    const auto scanMs = elapsedMs (start);

    REQUIRE (folders.at ("scanning") == false);
    CHECK (folders.at ("folders")[0].at ("fileCount") == 5000);
    CHECK (folders.at ("folders")[0].at ("problemCount") == 0);

    double slowestSearch = 0.0;
    double slowestSearchWall = 0.0;
    for (const auto& params : {json{{"query", "kick 49"}, {"limit", 500}}, json{{"query", "KICK"}, {"offset", 4900}},
                               json{{"query", "no such sample"}}, json{{"folder", pathOf (samples.file ("Pack 3"))}}})
    {
        const auto span = ownTime.start();
        const auto result = dispatcher.dispatch ("samples.search", params);
        slowestSearch = std::max (slowestSearch, span.milliseconds());
        slowestSearchWall = std::max (slowestSearchWall, span.wallMilliseconds());
        REQUIRE (result.ok());
    }

    WARN ("indexed 5000 files in " << scanMs << " ms; slowest of " << calls << " commands meanwhile " << slowest
                                   << " ms (wall clock " << slowestWall << " ms); slowest search " << slowestSearch
                                   << " ms (wall clock " << slowestSearchWall << " ms)");
    CHECK (slowest < 50.0);
    CHECK (slowestSearch < 100.0);
    CHECK (call (dispatcher, "samples.search", {{"query", "kick"}}).at ("total") == 5000);
    CHECK (call (dispatcher, "samples.search", {{"folder", pathOf (samples.file ("Pack 3"))}}).at ("total") == 500);
}

TEST_CASE ("T-148 AC1 100 folders of 2,000 files block no command for 50 ms during the first scan and a rescan",
           "[samples][timing]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("template.wav"));

    // Every sample folder is a link to the same real folder, so 200,000 files are indexed but only 2,000 written.
    // Windows needs a privilege for links: smaller real folders there.
    constexpr int numFolders = 100;
#if JUCE_WINDOWS
    constexpr int filesPerFolder = 100;
#else
    constexpr int filesPerFolder = 2000;
#endif
    const auto fill = [&] (const juce::File& folder)
    {
        for (int i = 0; i < filesPerFolder; ++i)
        {
            const auto kit = folder.getChildFile ("Kit " + juce::String (i % 20));
            if (i < 20)
                REQUIRE (kit.createDirectory().wasOk());
            fs::copy_file (pathOf (samples.file ("template.wav")),
                           pathOf (kit.getChildFile ("Kick " + juce::String (i).paddedLeft ('0', 4) + ".wav")));
        }
    };
    std::vector<std::string> folders;
    for (int i = 0; i < numFolders; ++i)
    {
        const auto folder = samples.file ("Folder " + juce::String (i));
#if JUCE_WINDOWS
        fill (folder);
#else
        if (i == 0)
            fill (samples.file ("real"));
        fs::create_directory_symlink (pathOf (samples.file ("real")), pathOf (folder));
#endif
        folders.push_back (pathOf (folder));
    }

    const OwnTime ownTime; // T-215: not the time in which other programs have the CPU
    double slowest = 0.0;
    double slowestWall = 0.0;
    std::string slowestCall;
    int calls = 0;
    const auto timed = [&] (std::string_view method, const json& params = json::object())
    {
        const auto span = ownTime.start();
        auto result = dispatcher.dispatch (method, params);
        const auto ms = span.milliseconds();
        slowestWall = std::max (slowestWall, span.wallMilliseconds());
        ++calls;
        if (ms > slowest)
        {
            slowest = ms;
            slowestCall = std::string (method) + " " + params.dump();
        }
        REQUIRE (result.ok());
        return result.value();
    };
    // Uses the library like a busy client until the scan has ended, and checks the slowest command.
    const auto useUntilScanned = [&] (const std::string& phase, std::chrono::steady_clock::time_point start)
    {
        for (int i = 0; elapsedMs (start) < 120000.0; ++i)
        {
            if (timed ("samples.getFolders").at ("scanning") == false)
                break;
            const auto& folder = folders[static_cast<std::size_t> (i % numFolders)];
            timed ("samples.search", {{"query", "kick 19"}});
            timed ("samples.search", {{"query", "kick"}, {"offset", 150000}});
            timed ("samples.search", {{"folder", folder}});
            timed ("samples.listSubfolders", {{"path", folder}});
            juce::Thread::sleep (5);
        }
        WARN (phase << ": " << elapsedMs (start) << " ms; slowest of " << calls << " commands " << slowest << " ms ("
                    << slowestCall << "); slowest by the wall clock " << slowestWall << " ms");
        CHECK (slowest < 50.0);
        CHECK (call (dispatcher, "samples.getFolders").at ("scanning") == false);
        CHECK (call (dispatcher, "samples.search").at ("total") == numFolders * filesPerFolder);
        slowest = 0.0;
        slowestWall = 0.0;
        calls = 0;
    };

    auto start = std::chrono::steady_clock::now();
    for (const auto& folder : folders)
        timed ("samples.addFolder", {{"path", folder}});
    useUntilScanned ("first scan", start);

    start = std::chrono::steady_clock::now();
    timed ("samples.rescan");
    useUntilScanned ("rescan", start);

    // All files are found and sorted; a removed folder is gone at once.
    const auto page = timed ("samples.search", {{"query", "kick 0001"}, {"limit", 500}});
    CHECK (page.at ("total") == numFolders);
    CHECK (page.at ("files")[0].at ("path").get<std::string>() < page.at ("files")[1].at ("path").get<std::string>());
    timed ("samples.removeFolder", {{"path", folders[0]}});
    CHECK (timed ("samples.search", {{"query", "kick 0001"}}).at ("total") == numFolders - 1);
    CHECK (slowest < 50.0);
}

TEST_CASE ("T-148 AC1 a hanging drive blocks no command, no other folder and no removal", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("network/a.wav"));
    writeSample (samples.file ("local/b.wav"));

    const HangingDrive drive;
    drive.install (dispatcher, samples.file ("network"));
    call (dispatcher, "samples.addFolder", {{"path", pathOf (samples.file ("network"))}});
    drive.waitUntilHanging();

    // These would never return if a command waited for the scan.
    call (dispatcher, "samples.addFolder", {{"path", pathOf (samples.file ("local"))}});
    for (int i = 0; i < 6000 && call (dispatcher, "samples.search").at ("total") == 0; ++i)
        juce::Thread::sleep (5);
    CHECK (search (dispatcher) == Names{"b.wav"});
    call (dispatcher, "samples.rescan");
    const auto folders = call (dispatcher, "samples.getFolders");
    CHECK (folders.at ("scanning") == true);
    CHECK (folders.at ("folders")[0].at ("state") == "pending");
    CHECK (folders.at ("folders")[0].at ("scanning") == true);

    const auto left = call (dispatcher, "samples.removeFolder", {{"path", pathOf (samples.file ("network"))}});
    CHECK (names (left.at ("folders")) == Names{"local"});
    waitForScan (dispatcher);
    CHECK (search (dispatcher) == Names{"b.wav"});
    drive.release();
}

TEST_CASE ("T-148 only two scans work at a time, and stalled drives give their places to other folders", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;

    struct Drives
    {
        std::mutex mutex;
        std::condition_variable changed;
        bool released = false;
        int working = 0;
        int mostWorking = 0;
    };
    const auto drives = std::make_shared<Drives>();
    dispatcher.context().sampleLibrary().readHookForTests = [drives] (const fs::path& path)
    {
        const auto name = path.filename().string();
        std::unique_lock lock (drives->mutex);
        if (name.starts_with ("dead"))
            drives->changed.wait (lock, [&] { return drives->released; });
        if (!name.ends_with (".wav"))
            return;
        drives->mostWorking = std::max (drives->mostWorking, ++drives->working);
        lock.unlock();
        juce::Thread::sleep (2);
        lock.lock();
        --drives->working;
    };

    // More hanging drives than places, and all of them before the folders that work.
    for (int i = 0; i < 5; ++i)
    {
        const auto dead = samples.file ("dead" + juce::String (i));
        for (int file = 0; file < 20; ++file)
            writeSample (dead.getChildFile ("d" + juce::String (file) + ".wav"));
        call (dispatcher, "samples.addFolder", {{"path", pathOf (dead)}});
    }
    for (int i = 0; i < 5; ++i)
    {
        const auto alive = samples.file ("alive" + juce::String (i));
        for (int file = 0; file < 20; ++file)
            writeSample (alive.getChildFile ("a" + juce::String (file) + ".wav"));
        call (dispatcher, "samples.addFolder", {{"path", pathOf (alive)}});
    }
    for (int i = 0; i < 6000 && call (dispatcher, "samples.search").at ("total") < 100; ++i)
        juce::Thread::sleep (5);
    CHECK (call (dispatcher, "samples.search").at ("total") == 100);
    CHECK (call (dispatcher, "samples.getFolders").at ("scanning") == true);

    // When the drives answer again, their scans continue, but not all at once.
    {
        const std::scoped_lock lock (drives->mutex);
        drives->released = true;
        drives->changed.notify_all();
    }
    waitForScan (dispatcher);
    CHECK (call (dispatcher, "samples.search").at ("total") == 200);
    const std::scoped_lock lock (drives->mutex);
    CHECK (drives->mostWorking >= 1);
    CHECK (drives->mostWorking <= 2);
}

TEST_CASE ("T-148 a folder is reported as unreadable if no scan thread can be started", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("one/a.wav"));
    writeSample (samples.file ("two/b.wav"));
    auto& library = dispatcher.context().sampleLibrary();
    int allowedThreads = 0;
    SECTION ("no thread at all") {}
    SECTION ("only the coordinator thread")
    {
        allowedThreads = 1;
    }
    const auto started = std::make_shared<std::atomic<int>> (0);
    const auto allowed = std::make_shared<std::atomic<int>> (allowedThreads);
    library.threadStartHookForTests = [started, allowed]
    {
        if (++*started > *allowed)
            throw std::system_error (std::make_error_code (std::errc::resource_unavailable_try_again));
    };

    call (dispatcher, "samples.addFolder", {{"path", pathOf (samples.file ("one"))}});
    call (dispatcher, "samples.addFolder", {{"path", pathOf (samples.file ("two"))}});
    const auto folders = waitForScan (dispatcher).at ("folders");
    // Every start was tried and refused: the coordinator's by each command, or the two scans' by the coordinator.
    CHECK (*started == (allowedThreads == 0 ? 2 : 3));
    REQUIRE (folders.size() == 2);
    for (const auto& folder : folders)
    {
        CHECK (folder.at ("state") == "unreadable");
        CHECK (folder.at ("scanning") == false);
        REQUIRE (folder.at ("problemCount") == 1);
        CHECK (folder.at ("problems")[0].at ("path") == folder.at ("path"));
        CHECK (folder.at ("problems")[0].at ("reason").get<std::string>().find ("no thread") != std::string::npos);
    }
    CHECK (search (dispatcher).empty());

    *allowed = 1000;
    call (dispatcher, "samples.rescan");
    waitForScan (dispatcher);
    CHECK (search (dispatcher) == Names{"a.wav", "b.wav"});
}

TEST_CASE ("T-148 the number of files in all sample folders is limited and reported", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    for (const auto* name : {"one/a.wav", "one/b.wav", "two/c.wav", "two/d.wav", "two/sub/e.wav"})
        writeSample (samples.file (name));
    dispatcher.context().sampleLibrary().maxFiles = 3;

    addAndScan (dispatcher, samples.file ("one"));
    auto folders = addAndScan (dispatcher, samples.file ("two")).at ("folders");
    CHECK (folders[0].at ("fileCount") == 2);
    CHECK (folders[0].at ("problemCount") == 0);
    CHECK (folders[1].at ("state") == "ready");
    CHECK (folders[1].at ("fileCount") == 1);
    REQUIRE (folders[1].at ("problemCount") == 1);
    CHECK (folders[1].at ("problems")[0].at ("path") == pathOf (samples.file ("two")));
    const auto reason = folders[1].at ("problems")[0].at ("reason").get<std::string>();
    CHECK (reason.starts_with ("only 1 files of this folder are listed: all sample folders together can hold 3 files"));
    CHECK (call (dispatcher, "samples.search").at ("total") == 3);

    // A rescan keeps the places of the files that are there.
    call (dispatcher, "samples.rescan");
    folders = waitForScan (dispatcher).at ("folders");
    CHECK (folders[0].at ("fileCount") == 2);
    CHECK (folders[1].at ("fileCount") == 1);

    // Deleted files and removed folders make room.
    REQUIRE (samples.file ("one/a.wav").deleteFile());
    call (dispatcher, "samples.rescan", {{"path", pathOf (samples.file ("one"))}});
    waitForScan (dispatcher);
    call (dispatcher, "samples.rescan", {{"path", pathOf (samples.file ("two"))}});
    CHECK (waitForScan (dispatcher).at ("folders")[1].at ("fileCount") == 2);
    call (dispatcher, "samples.removeFolder", {{"path", pathOf (samples.file ("one"))}});
    call (dispatcher, "samples.rescan");
    folders = waitForScan (dispatcher).at ("folders");
    CHECK (folders[0].at ("fileCount") == 3);
    CHECK (folders[0].at ("problemCount") == 0);
}

TEST_CASE ("T-148 quitting during a scan waits only a limited time for a hanging drive", "[samples]")
{
    const HangingDrive drive;
    const TempDir samples;
    writeSample (samples.file ("a.wav"));
    {
        TestEngine testEngine;
        double destroyMs = 0.0;
        {
            auto dispatcher = std::make_unique<CommandDispatcher> (testEngine.engine());
            drive.install (*dispatcher, samples.path());
            dispatcher->context().sampleLibrary().shutdownTimeout = std::chrono::milliseconds (100);
            call (*dispatcher, "samples.addFolder", {{"path", pathOf (samples.path())}});
            drive.waitUntilHanging();
            const auto start = std::chrono::steady_clock::now();
            dispatcher.reset();
            destroyMs = elapsedMs (start);
        }
        CHECK (destroyMs < 5000.0);
    }
    // The thread left behind outlived the engine; it ends when the drive answers.
    drive.release();
    CHECK (drive.forgotten());
}

TEST_CASE ("T-148 quitting does not hang after all sample folders were removed", "[samples]")
{
    TestEngine testEngine;
    const TempDir samples;
    writeSample (samples.file ("one/a.wav"));
    writeSample (samples.file ("two/b.wav"));

    auto library = std::make_unique<vibe::samples::SampleLibrary> (testEngine.engine());
    const auto token = std::make_shared<int> (0); // owned by the scans through their hook
    library->readHookForTests = [token] (const fs::path&) {};
    REQUIRE (library->add (samples.file ("one")));
    REQUIRE (library->add (samples.file ("two")));
    library->readHookForTests = nullptr;
    for (int i = 0; i < 6000 && library->folders().scanning; ++i)
        juce::Thread::sleep (5);
    REQUIRE_FALSE (library->folders().scanning);
    REQUIRE (library->remove (samples.file ("one")));
    REQUIRE (library->remove (samples.file ("two")));

    // The coordinator has nothing left to do once it has freed the scans; then it sleeps until it is woken.
    for (int i = 0; i < 6000 && token.use_count() > 1; ++i)
        juce::Thread::sleep (5);
    REQUIRE (token.use_count() == 1);
    juce::Thread::sleep (100);

    // On a thread of its own, so that a hang fails this test instead of blocking the suite.
    std::promise<void> destroyed;
    auto done = destroyed.get_future();
    std::thread (
        [owned = std::move (library), finished = std::move (destroyed)]() mutable
        {
            owned.reset();
            finished.set_value();
        })
        .detach();
    CHECK (done.wait_for (std::chrono::seconds (20)) == std::future_status::ready);
}

TEST_CASE ("T-148 AC2 added, changed and removed files appear after a rescan", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("Kick.wav"));
    writeSample (samples.file ("Drums/Snare.wav"));
    addAndScan (dispatcher, samples.path());
    CHECK (search (dispatcher) == Names{"Kick.wav", "Snare.wav"});

    REQUIRE (samples.file ("Drums").deleteRecursively());
    writeSample (samples.file ("Hats/Closed Hat.wav"));
    writeSample (samples.file ("Kick.wav"), 0.5);
    CHECK (search (dispatcher) == Names{"Kick.wav", "Snare.wav"}); // the index changes only by a scan

    const auto started = call (dispatcher, "samples.rescan", {{"path", pathOf (samples.path())}});
    CHECK (started.at ("folders")[0].at ("path") == pathOf (samples.path()));
    waitForScan (dispatcher);
    const auto files = call (dispatcher, "samples.search").at ("files");
    REQUIRE (names (files) == Names{"Closed Hat.wav", "Kick.wav"});
    CHECK_THAT (files[1].at ("lengthSeconds").get<double>(), Catch::Matchers::WithinAbs (0.5, 1.0e-4));
    const auto tree = call (dispatcher, "samples.listSubfolders", {{"path", pathOf (samples.path())}});
    CHECK (names (tree.at ("folders")) == Names{"Hats"});
}

TEST_CASE ("T-148 AC2 the sample folders survive an engine restart", "[samples]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir settings;
    const TempDir samples;
    writeSample (samples.file ("one/a.wav"));
    writeSample (samples.file ("two/b.wav"));
    writeSample (samples.file ("three/c.wav"));

    const auto run = [&settings] (const auto& body)
    {
        vibe::EngineHostOptions options;
        options.applicationName = "VibeDAWTests";
        options.settingsDirectory = settings.path();
        vibe::EngineHost host (options);
        CommandDispatcher dispatcher (host.engine());
        body (dispatcher);
    };

    run (
        [&] (CommandDispatcher& dispatcher)
        {
            CHECK (call (dispatcher, "samples.getFolders") == json ({{"folders", json::array()}, {"scanning", false}}));
            for (const auto* name : {"two", "one", "three"})
                addAndScan (dispatcher, samples.file (name));
            call (dispatcher, "samples.removeFolder", {{"path", pathOf (samples.file ("three"))}});
        });
    run (
        [&] (CommandDispatcher& dispatcher)
        {
            const auto folders = waitForScan (dispatcher); // scanned without a command
            CHECK (names (folders.at ("folders")) == Names{"two", "one"});
            CHECK (search (dispatcher) == Names{"a.wav", "b.wav"});
        });
}

TEST_CASE ("T-148 AC1 no command waits for a slow write of the settings, and quitting at once keeps the last change",
           "[samples][settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir settings;
    const TempDir samples;
    for (const auto* name : {"one", "two", "three"})
        writeSample (samples.file (name).getChildFile ("a.wav"));
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();

    std::atomic<int> writes{0};
    {
        vibe::EngineHost host (options);
        CommandDispatcher dispatcher (host.engine());
        auto& file = dynamic_cast<vibe::SettingsFile&> (host.engine().getPropertyStorage().getPropertiesFile());
        file.setWriteHookForTests (
            [&writes]
            {
                ++writes;
                juce::Thread::sleep (300);
            });

        double slowest = 0.0;
        const auto timed = [&] (std::string_view method, const json& params = json::object())
        {
            const auto start = std::chrono::steady_clock::now();
            const auto result = dispatcher.dispatch (method, params);
            slowest = std::max (slowest, elapsedMs (start));
            REQUIRE (result.ok());
        };
        for (const auto* name : {"one", "two", "three"})
        {
            timed ("samples.addFolder", {{"path", pathOf (samples.file (name))}});
            timed ("samples.getFolders");
            timed ("settings.get");
        }
        timed ("samples.removeFolder", {{"path", pathOf (samples.file ("two"))}});
        timed ("samples.rescan");
        CHECK (slowest < 50.0);
        CHECK (writes <= 1); // the first write still runs, so every command came back during it
    }
    CHECK (writes >= 2);
    CHECK (settings.file ("Settings.xml").loadFileAsString().contains ("three"));
    CHECK_FALSE (settings.file ("Settings.xml.journal").exists()); // a clean quit

    vibe::EngineHost host (options);
    CommandDispatcher dispatcher (host.engine());
    CHECK (names (call (dispatcher, "samples.getFolders").at ("folders")) == Names{"one", "three"});
}

TEST_CASE ("T-215 AC1 no sample folder command waits for a stuck disk, and the change is kept as soon as it answers",
           "[samples][settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir settings;
    const TempDir samples;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    const auto journalSize = [&] { return settings.file ("Settings.xml.journal").getSize(); };
    {
        vibe::EngineHost host (options);
        CommandDispatcher dispatcher (host.engine());
        auto& file = dynamic_cast<vibe::SettingsFile&> (host.engine().getPropertyStorage().getPropertiesFile());
        // Neither the journal nor Settings.xml can be written for a while.
        std::promise<void> diskAnswers;
        const auto stuck = [released = diskAnswers.get_future().share()]
        { (void)released.wait_for (std::chrono::seconds (10)); };
        file.setJournalHookForTests (stuck);
        file.setWriteHookForTests (stuck);
        const auto sizeBefore = journalSize();

        const OwnTime ownTime;
        double slowest = 0.0;
        for (const auto* name : {"one", "two", "three"})
        {
            const auto span = ownTime.start();
            const auto result = dispatcher.dispatch ("samples.addFolder", {{"path", pathOf (samples.file (name))}});
            slowest = std::max (slowest, span.milliseconds());
            REQUIRE (result.ok());
        }
        CHECK (slowest < 50.0);
        CHECK (journalSize() == sizeBefore);

        diskAnswers.set_value();
        file.waitForJournalForTests();
        CHECK (journalSize() > sizeBefore);
        juce::MemoryBlock journal;
        REQUIRE (settings.file ("Settings.xml.journal").loadFileAsData (journal));
        const std::string_view content (static_cast<const char*> (journal.getData()), journal.getSize());
        CHECK (content.find ("three") != std::string_view::npos);
    }
    vibe::EngineHost host (options);
    CommandDispatcher dispatcher (host.engine());
    CHECK (names (call (dispatcher, "samples.getFolders").at ("folders")) == Names{"one", "two", "three"});
}

TEST_CASE ("T-215 AC1 a stored change is in the journal when the command returns, unless that takes over 20 ms",
           "[samples][settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir settings;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    vibe::EngineHost host (options);
    auto& file = dynamic_cast<vibe::SettingsFile&> (host.engine().getPropertyStorage().getPropertiesFile());
    file.setJournalHookForTests ([] { juce::Thread::sleep (5); });
    const auto journalSize = [&] { return settings.file ("Settings.xml.journal").getSize(); };

    // On a busy machine a store() may take over 20 ms and return without the record; one that returns earlier may not.
    int waited = 0;
    for (int i = 0; i < 200 && waited < 5; ++i)
    {
        file.waitForJournalForTests();
        const auto sizeBefore = journalSize();
        file.setValue ("t215", i);
        const auto start = std::chrono::steady_clock::now();
        REQUIRE (file.store (vibe::SettingsFile::Wait::briefly));
        if (elapsedMs (start) >= 20.0)
            continue;
        ++waited;
        CHECK (journalSize() > sizeBefore);
    }
    CHECK (waited == 5);
}

TEST_CASE ("T-215 AC1 settings that no command stored do not stop the message thread while the disk is stuck",
           "[samples][settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir settings;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    std::promise<void> diskAnswers; // outlives the engine, whose threads wait for it
    std::atomic<bool> gaveUp{false};
    {
        vibe::EngineHost host (options);
        auto& file = dynamic_cast<vibe::SettingsFile&> (host.engine().getPropertyStorage().getPropertiesFile());
        const auto stuck = [released = diskAnswers.get_future().share(), &gaveUp]
        {
            if (released.wait_for (std::chrono::seconds (10)) == std::future_status::timeout)
                gaveUp = true;
        };
        file.setJournalHookForTests (stuck);
        file.setWriteHookForTests (stuck);

        file.setValue ("t215", "changed");
        for (int i = 0; i < 2000 && file.needsToBeSaved(); ++i) // the timer stores it after about 2 s
            vibe::test::pumpMessageLoop (5);
        CHECK_FALSE (file.needsToBeSaved());
        CHECK_FALSE (gaveUp); // a timer callback that waited for the disk would only end now
        diskAnswers.set_value();
    }
    CHECK (settings.file ("Settings.xml").loadFileAsString().contains ("t215"));
}

TEST_CASE ("T-148 AC2 a crash right after a command keeps the change, even before the settings file is written",
           "[samples][settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir settings;
    const TempDir afterCrash;
    const TempDir samples;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();

    std::promise<void> finishWrites;
    {
        vibe::EngineHost host (options);
        CommandDispatcher dispatcher (host.engine());
        auto& file = dynamic_cast<vibe::SettingsFile&> (host.engine().getPropertyStorage().getPropertiesFile());
        // A command that waited for the write would wait 10 s.
        file.setWriteHookForTests ([released = finishWrites.get_future().share()]
                                   { (void)released.wait_for (std::chrono::seconds (10)); });
        for (const auto* name : {"one", "two", "three"})
            call (dispatcher, "samples.addFolder", {{"path", pathOf (samples.file (name))}});
        call (dispatcher, "samples.removeFolder", {{"path", pathOf (samples.file ("one"))}});

        // What a killed engine leaves behind: the files as they are now. A command that takes over 20 ms to write its
        // change returns before that (T-215), so wait for it here. "T-215 AC1 a stored change..." checks the wait.
        file.waitForJournalForTests();
        CHECK_FALSE (settings.file ("Settings.xml").loadFileAsString().contains ("two"));
        for (const auto& left : settings.path().findChildFiles (juce::File::findFiles, false))
        {
            juce::MemoryBlock content;
            REQUIRE (left.loadFileAsData (content));
            REQUIRE (afterCrash.file (left.getFileName()).replaceWithData (content.getData(), content.getSize()));
        }
        finishWrites.set_value();
    }

    options.settingsDirectory = afterCrash.path();
    vibe::EngineHost host (options);
    CommandDispatcher dispatcher (host.engine());
    CHECK (names (call (dispatcher, "samples.getFolders").at ("folders")) == Names{"two", "three"});
}

TEST_CASE ("T-148 a folder that cannot be stored is not added", "[samples][settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir folder;
    REQUIRE (folder.file ("file").replaceWithText ("not a folder"));
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = folder.file ("file/settings");
    vibe::EngineHost host (options);
    CommandDispatcher dispatcher (host.engine());

    const auto result = dispatcher.dispatch ("samples.addFolder", {{"path", pathOf (folder.path())}});
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::ioError);
    CHECK (call (dispatcher, "samples.getFolders").at ("folders").empty());
}

TEST_CASE ("T-148 AC3 Unicode folder and file names are listed and found ignoring case", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    const auto root = samples.file (utf8 ("Pr\xc3\xb3"
                                          "bki \xe9\x9f\xb3"));                // "Próbki" + CJK
    const auto zolw = utf8 ("\xc5\xbb\xc3\x93\xc5\x81W \xf0\x9f\xa5\x81.wav"); // "ŻÓŁW" + drum emoji
    writeSample (root.getChildFile (utf8 ("B\xc4\x99"
                                          "bny"))
                     .getChildFile (zolw));                                  // "Bębny"
    writeSample (root.getChildFile (utf8 ("\xd0\x91\xd0\xb0\xd1\x81.wav"))); // Cyrillic "Бас"

    const auto folders = addAndScan (dispatcher, root).at ("folders");
    CHECK (folders[0].at ("name") == root.getFileName().toStdString());
    CHECK (folders[0].at ("problemCount") == 0);

    const auto found =
        call (dispatcher, "samples.search", {{"query", "\xc5\xbc\xc3\xb3\xc5\x82w"}}).at ("files"); // "żółw"
    REQUIRE (names (found) == Names{zolw.toStdString()});
    CHECK (juce::File (juce::String::fromUTF8 (found[0].at ("path").get<std::string>().c_str())).existsAsFile());
    CHECK (search (dispatcher, {{"query", "\xd0\xb1\xd0\x90\xd1\x81"}}).size() == 1);

    const auto tree = call (dispatcher, "samples.listSubfolders", {{"path", pathOf (root)}});
    REQUIRE (tree.at ("folders").size() == 1);
    CHECK (search (dispatcher, {{"folder", tree.at ("folders")[0].at ("path")}}) == Names{zolw.toStdString()});
    (void)call (dispatcher, "samples.search").dump(); // valid UTF-8
}

TEST_CASE ("T-148 AC3 missing folders are reported, stay in the list and are found again by a rescan", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("here/a.wav"));
    addAndScan (dispatcher, samples.file ("here"));

    auto folders = addAndScan (dispatcher, samples.file ("later")).at ("folders");
    REQUIRE (folders.size() == 2);
    CHECK (folders[0].at ("state") == "ready");
    CHECK (folders[1].at ("state") == "missing");
    CHECK (folders[1].at ("fileCount") == 0);
    CHECK (search (dispatcher) == Names{"a.wav"});

    writeSample (samples.file ("later/b.wav"));
    REQUIRE (samples.file ("here").deleteRecursively());
    call (dispatcher, "samples.rescan");
    folders = waitForScan (dispatcher).at ("folders");
    CHECK (folders[0].at ("state") == "missing");
    CHECK (folders[1].at ("state") == "ready");
    CHECK (search (dispatcher) == Names{"b.wav"});

    // A file is not a folder.
    folders = addAndScan (dispatcher, samples.file ("later/b.wav")).at ("folders");
    CHECK (folders[2].at ("state") == "unreadable");
    CHECK (folders[2].at ("problems")[0].at ("reason") == "not a folder");
}

#if !JUCE_WINDOWS // POSIX file modes; on Windows a file in place of a folder covers "unreadable" (above)
TEST_CASE ("T-148 AC3 an unreadable folder or subfolder is reported and the rest is indexed", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("a.wav"));
    writeSample (samples.file ("locked/b.wav"));

    {
        const Unreadable locked (samples.file ("locked"));
        call (dispatcher, "samples.addFolder", {{"path", pathOf (samples.path())}});
        const auto folders = addAndScan (dispatcher, samples.file ("locked")).at ("folders");
        CHECK (folders[0].at ("state") == "ready");
        CHECK (folders[0].at ("problemCount") == 1);
        CHECK (folders[0].at ("problems") ==
               json::array ({{{"path", pathOf (samples.file ("locked"))}, {"reason", "permission denied"}}}));
        CHECK (folders[1].at ("state") == "unreadable");
        CHECK (folders[1].at ("problems")[0].at ("reason") == "permission denied");
        CHECK (search (dispatcher) == Names{"a.wav"});
    }

    call (dispatcher, "samples.rescan");
    waitForScan (dispatcher);
    CHECK (search (dispatcher) == Names{"a.wav", "b.wav"});
}

TEST_CASE ("T-148 symbolic link loops end and every real folder is indexed once", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("root/drums/kick.wav"));
    writeSample (samples.file ("elsewhere/bass.wav"));
    const auto root = fs::path (pathOf (samples.file ("root")));
    fs::create_directory_symlink (".", root / "self");
    fs::create_directory_symlink ("..", root / "up");
    fs::create_directory_symlink ("/", root / "everything");
    fs::create_directory_symlink ("..", root / "drums" / "back");
    fs::create_directory_symlink ("drums", root / "a drums link");
    fs::create_directory_symlink (fs::path (pathOf (samples.file ("elsewhere"))), root / "linked");
    fs::create_symlink ("gone.wav", root / "dangling.wav");

    const auto folder = addAndScan (dispatcher, samples.file ("root")).at ("folders")[0];
    CHECK (folder.at ("state") == "ready");
    CHECK (folder.at ("problemCount") == 0);
    const auto files = call (dispatcher, "samples.search").at ("files");
    REQUIRE (names (files) == Names{"bass.wav", "kick.wav"});
    CHECK (files[0].at ("folder") == pathOf (samples.file ("root/linked")));
    CHECK (files[1].at ("folder") == pathOf (samples.file ("root/drums"))); // the real path, not a link
}

#if JUCE_LINUX // APFS refuses such names
TEST_CASE ("T-148 AC3 a file name that is not valid UTF-8 is reported, not listed", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("ok.wav"));
    fs::copy_file (pathOf (samples.file ("ok.wav")), fs::path (pathOf (samples.path())) / "caf\xe9.wav");

    const auto folders = addAndScan (dispatcher, samples.path());
    CHECK (folders.at ("folders")[0].at ("problems")[0].at ("reason") == "the name is not valid Unicode");
    (void)folders.dump();
    CHECK (search (dispatcher) == Names{"ok.wav"});
}
#endif
#endif

TEST_CASE ("T-148 the index holds format, length, sample rate and channels; damaged files are reported", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    const auto stereo = vibe::test::sineBuffer (0.25, 440.0, 44100.0, 2);
    juce::FlacAudioFormat flac;
    juce::AiffAudioFormat aiff;
    writeSample (samples.file ("a.WAV"), 0.5);
    REQUIRE (vibe::test::writeAudioFile (aiff, samples.file ("b.aif"), stereo, 44100.0));
    REQUIRE (vibe::test::writeAudioFile (flac, samples.file ("c.flac"), stereo, 44100.0));

    // An MP3 as export.audio writes it (the decoder is JUCE's).
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    call (dispatcher, "clip.importAudio",
          {{"trackId", track}, {"filePath", pathOf (samples.file ("a.WAV"))}, {"start", 0}});
    call (dispatcher, "export.audio", {{"path", pathOf (samples.file ("d.mp3"))}, {"format", "mp3"}});

    REQUIRE (samples.file ("empty.wav").create().wasOk());
    REQUIRE (samples.file ("noise.mp3").replaceWithText (juce::String::repeatedString ("not audio ", 5000)));
    juce::MemoryBlock cut;
    REQUIRE (samples.file ("a.WAV").loadFileAsData (cut));
    REQUIRE (samples.file ("cut.wav").replaceWithData (cut.getData(), 30));
    REQUIRE (samples.file ("notes.txt").replaceWithText ("not a sample"));
    REQUIRE (samples.file ("._a.WAV").replaceWithText ("macOS resource fork"));
    REQUIRE (samples.file ("folder.wav").createDirectory().wasOk());

    const auto folder = addAndScan (dispatcher, samples.path()).at ("folders")[0];
    const auto files = call (dispatcher, "samples.search").at ("files");
    REQUIRE (names (files) == Names{"a.WAV", "b.aif", "c.flac", "d.mp3"});
    CHECK (files[0] == json ({{"path", pathOf (samples.file ("a.WAV"))},
                              {"name", "a.WAV"},
                              {"folder", pathOf (samples.path())},
                              {"format", "wav"},
                              {"lengthSeconds", 0.5},
                              {"sampleRate", 48000.0},
                              {"channels", 1}}));
    for (const auto index : {1, 2})
    {
        CHECK (files[static_cast<std::size_t> (index)].at ("lengthSeconds") == 0.25);
        CHECK (files[static_cast<std::size_t> (index)].at ("sampleRate") == 44100.0);
        CHECK (files[static_cast<std::size_t> (index)].at ("channels") == 2);
    }
    CHECK (files[1].at ("format") == "aiff");
    CHECK (files[2].at ("format") == "flac");
    CHECK (files[3].at ("format") == "mp3");
    CHECK (files[3].at ("lengthSeconds").get<double>() >= 0.5);

    Names damaged;
    for (const auto& problem : folder.at ("problems"))
        damaged.push_back (
            juce::File (juce::String (problem.at ("path").get<std::string>())).getFileName().toStdString());
    std::sort (damaged.begin(), damaged.end());
    CHECK (damaged == Names{"cut.wav", "empty.wav", "noise.mp3"});
    CHECK (folder.at ("problemCount") == 3);
}

TEST_CASE ("T-148 search matches every word of the name, pages the result and filters by folder", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    for (const auto* name :
         {"Kick 808.wav", "808 Deep Kick.wav", "Snare 808.wav", "808/Clap.wav", "808/Loops/kick loop.wav"})
        writeSample (samples.file (name));
    addAndScan (dispatcher, samples.path());

    CHECK (search (dispatcher, {{"query", "  kick   808 "}}) == Names{"808 Deep Kick.wav", "Kick 808.wav"});
    CHECK (search (dispatcher, {{"query", "clap 808"}}).empty()); // the folder name does not count

    const Names all{"808 Deep Kick.wav", "Clap.wav", "Kick 808.wav", "kick loop.wav", "Snare 808.wav"};
    Names paged;
    for (int offset = 0; offset < 6; offset += 2)
    {
        const auto page = call (dispatcher, "samples.search", {{"offset", offset}, {"limit", 2}});
        CHECK (page.at ("total") == 5);
        CHECK (page.at ("offset") == offset);
        for (const auto& name : names (page.at ("files")))
            paged.push_back (name);
    }
    CHECK (paged == all);
    CHECK (search (dispatcher, {{"offset", 5}}).empty());

    const auto folder = pathOf (samples.file ("808"));
    CHECK (search (dispatcher, {{"folder", folder}}) == Names{"Clap.wav", "kick loop.wav"});
    CHECK (search (dispatcher, {{"folder", folder}, {"recursive", false}}) == Names{"Clap.wav"});

    auto tree = call (dispatcher, "samples.listSubfolders", {{"path", pathOf (samples.path())}});
    CHECK (tree.at ("fileCount") == 3);
    CHECK (tree.at ("folders") ==
           json::array ({{{"path", folder}, {"name", "808"}, {"fileCount", 2}, {"subfolderCount", 1}}}));
    tree = call (dispatcher, "samples.listSubfolders", {{"path", pathOf (samples.file ("808/Loops"))}});
    CHECK (tree.at ("fileCount") == 1);
    CHECK (tree.at ("folders").empty());
}

TEST_CASE ("T-200 AC1 a search finds the same files, order, pages and total as a check of every name", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("template.wav"));
    const auto library = samples.file ("library");
    const auto inner = library.getChildFile ("inner");

    struct File
    {
        std::string name;
        std::string path;
        juce::File file;
    };
    std::vector<File> files;
    const auto add = [&] (const juce::File& folder, const std::string& name)
    {
        const auto file = folder.getChildFile (utf8 (name.c_str()));
        REQUIRE (folder.createDirectory().wasOk());
        if (file.exists())
            return;
        REQUIRE (samples.file ("template.wav").copyFileTo (file));
        files.push_back ({name, pathOf (file), file});
    };
    // Names that begin alike or are equal (in several folders), and names of a few letters in any order, in which a
    // word begins at many places, more than once or only almost. Lower case, so that the order is that of the bytes.
    juce::Random random (200);
    INFO ("seed 200");
    for (int i = 0; i < 240; ++i)
    {
        const auto folder = std::array{library, library.getChildFile ("b"), inner,
                                       inner.getChildFile ("c")}[static_cast<std::size_t> (random.nextInt (4))];
        const auto number = std::to_string (random.nextInt (40));
        add (folder, "kick " + number + ".wav");
        add (folder, number + " kick kick.wav");
        std::string name;
        for (int length = 1 + random.nextInt (9); length > 0; --length)
            name += "kic k"[random.nextInt (5)];
        add (folder, "x" + name + "x.wav");
    }
    std::sort (files.begin(), files.end(),
               [] (const File& a, const File& b) { return a.name != b.name ? a.name < b.name : a.path < b.path; });

    const auto check = [&] (const juce::File& listed)
    {
        for (const auto& folder : {std::optional<juce::File>(), std::optional (inner)})
            for (const std::vector<std::string>& words :
                 {Names{}, Names{"kick"}, Names{"k"}, Names{"wav"}, Names{"kick", "1"}, Names{"1", "kick", "wav"},
                  Names{"kk"}, Names{"ckk", "ki"}, Names{"kick", "kick"}, Names{".wav", "x"}, Names{"kickx"},
                  Names{"kick", "missing"}, Names{"kickkickkickkickkickkickkickkickkickkick"}, Names{"v"}})
            {
                std::string query;
                for (const auto& word : words)
                    query += word + " ";
                std::vector<std::string> expected;
                for (const auto& file : files)
                    if (file.file.isAChildOf (listed) && (!folder || file.file.isAChildOf (*folder)) &&
                        std::all_of (words.begin(), words.end(),
                                     [&] (const auto& word) { return file.name.find (word) != std::string::npos; }))
                        expected.push_back (file.path);

                json params{{"query", query}, {"limit", 37}};
                if (folder)
                    params["folder"] = pathOf (*folder);
                std::vector<std::string> found;
                for (std::size_t offset = 0; offset <= expected.size() + 37; offset += 37)
                {
                    params["offset"] = offset;
                    const auto page = call (dispatcher, "samples.search", params);
                    INFO (params.dump());
                    CHECK (page.at ("total") == expected.size());
                    CHECK (page.at ("files").size() ==
                           std::min<std::size_t> (37, expected.size() - std::min (expected.size(), offset)));
                    for (const auto& file : page.at ("files"))
                        found.push_back (file.at ("path").get<std::string>());
                }
                INFO (params.dump());
                CHECK (found == expected);
            }
    };

    addAndScan (dispatcher, library);
    check (library);
    addAndScan (dispatcher, inner); // its files are in the index twice now, but listed once
    check (library);
    call (dispatcher, "samples.removeFolder", {{"path", pathOf (library)}});
    check (inner); // before or after its files have left the index
    waitForScan (dispatcher);
    check (inner);
}

TEST_CASE ("T-148 sample folders nested in each other list every file once", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("a.wav"));
    writeSample (samples.file ("drums/kick.wav"));
    addAndScan (dispatcher, samples.file ("drums"));
    const auto folders = addAndScan (dispatcher, samples.path()).at ("folders");
    CHECK (folders[0].at ("fileCount") == 1);
    CHECK (folders[1].at ("fileCount") == 2);
    CHECK (search (dispatcher) == Names{"a.wav", "kick.wav"});
    CHECK (call (dispatcher, "samples.search").at ("total") == 2);

    call (dispatcher, "samples.removeFolder", {{"path", pathOf (samples.path())}});
    CHECK (search (dispatcher) == Names{"kick.wav"});
}

TEST_CASE ("T-148 nested sample folders in different spelling list every file once where file names ignore case",
           "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    dispatcher.context().sampleLibrary().namesIgnoreCase = true;
    const TempDir samples;
    writeSample (samples.file ("Packs/a.wav"));
    writeSample (samples.file ("Packs/Drums/kick.wav"));
#if !JUCE_WINDOWS // where names are case-sensitive, a link stands for the other spelling
    if (juce::File::areFileNamesCaseSensitive())
        fs::create_directory_symlink ("Packs", fs::path (pathOf (samples.file ("packs"))));
#endif
    addAndScan (dispatcher, samples.file ("Packs"));
    const auto folders = addAndScan (dispatcher, samples.file ("packs/Drums")).at ("folders");
    REQUIRE (folders.size() == 2);
    CHECK (folders[1].at ("fileCount") == 1);

    auto found = call (dispatcher, "samples.search");
    CHECK (names (found.at ("files")) == Names{"a.wav", "kick.wav"});
    CHECK (found.at ("total") == 2);
    for (const auto* spelling : {"Packs/Drums", "packs/Drums"})
    {
        const auto folder = pathOf (samples.file (spelling));
        CHECK (search (dispatcher, {{"folder", folder}}) == Names{"kick.wav"});
        CHECK (call (dispatcher, "samples.listSubfolders", {{"path", folder}}).at ("fileCount") == 1);
    }

    call (dispatcher, "samples.removeFolder", {{"path", pathOf (samples.file ("Packs"))}});
    found = call (dispatcher, "samples.search");
    REQUIRE (names (found.at ("files")) == Names{"kick.wav"});
    CHECK (found.at ("files")[0].at ("folder") == pathOf (samples.file ("packs/Drums")));
}

TEST_CASE ("T-148 the system's own folders are left out", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    for (const auto* name :
         {"a.wav", "$RECYCLE.BIN/S-1-5/deleted.wav", "System Volume Information/b.wav", "Drums/Recycled kicks/c.wav"})
        writeSample (samples.file (name));
    const auto folder = addAndScan (dispatcher, samples.path()).at ("folders")[0];
    CHECK (folder.at ("problemCount") == 0);
    CHECK (search (dispatcher) == Names{"a.wav", "c.wav"});
}

#if JUCE_WINDOWS
TEST_CASE ("T-148 online-only cloud files are reported and not opened", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("a.wav"));
    writeSample (samples.file ("cloud.wav"));
    const auto cloud = samples.file ("cloud.wav").getFullPathName();
    REQUIRE (SetFileAttributesW (cloud.toWideCharPointer(), FILE_ATTRIBUTE_OFFLINE) != 0);
    const auto folder = addAndScan (dispatcher, samples.path()).at ("folders")[0];
    CHECK (search (dispatcher) == Names{"a.wav"});
    REQUIRE (folder.at ("problemCount") == 1);
    CHECK (folder.at ("problems")[0].at ("reason").get<std::string>().starts_with ("online-only"));
}
#endif

TEST_CASE ("T-148 adding, removing and asking for wrong folders", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    writeSample (samples.file ("in/a.wav"));
    const auto in = pathOf (samples.file ("in"));
    addAndScan (dispatcher, samples.file ("in"));

    // The same folder (also with a trailing separator) is added once.
    const auto again = in + static_cast<char> (fs::path::preferred_separator);
    CHECK (call (dispatcher, "samples.addFolder", {{"path", again}}).at ("folders").size() == 1);

    for (const auto* path : {"", "relative/folder", "~/Samples"})
        checkError (dispatcher, "samples.addFolder", {{"path", path}}, ErrorCode::invalidParams, "params.path");
#if !JUCE_WINDOWS
    checkError (dispatcher, "samples.addFolder", {{"path", "/"}}, ErrorCode::invalidParams, "params.path");
#endif

    const auto outside = pathOf (samples.path());
    checkError (dispatcher, "samples.removeFolder", {{"path", outside}}, ErrorCode::notFound, outside);
    checkError (dispatcher, "samples.rescan", {{"path", outside}}, ErrorCode::notFound, outside);
    checkError (dispatcher, "samples.listSubfolders", {{"path", outside}}, ErrorCode::notFound, outside);
    checkError (dispatcher, "samples.search", {{"folder", outside}}, ErrorCode::notFound, outside);
    // ".." does not lead out of the sample folder.
    for (const auto* suffix : {"/..", "/../", "/x/../.."})
        checkError (dispatcher, "samples.search", {{"folder", in + suffix}}, ErrorCode::invalidParams, "params.folder");
    checkError (dispatcher, "samples.addFolder", {{"path", in + "/.."}}, ErrorCode::invalidParams, "params.path");
    // Other spellings of the same folder are not another folder.
    for (const auto* suffix : {"/.", "/./", "/./x"})
        checkError (dispatcher, "samples.addFolder", {{"path", in + suffix}}, ErrorCode::invalidParams, "params.path");
#if !JUCE_WINDOWS
    for (const auto* root : {"/.", "//", "//."})
        checkError (dispatcher, "samples.addFolder", {{"path", root}}, ErrorCode::invalidParams, "params.path");
    CHECK (call (dispatcher, "samples.addFolder", {{"path", "/" + in}}).at ("folders").size() == 1);
#endif
    CHECK_FALSE (dispatcher.dispatch ("samples.search", {{"limit", 501}}).ok());

    // A folder without audio files inside a sample folder is empty, not an error.
    CHECK (search (dispatcher, {{"folder", in + "/other"}}).empty());

    // Not project state: no project is open and nothing was created.
    CHECK (dispatcher.context().project() == nullptr);

    // Read-only connections can look and rescan, but not change the list (ADR-021).
    for (const auto* method : {"samples.addFolder", "samples.removeFolder"})
        CHECK (dispatcher.dispatch (method, {{"path", in}}, AccessLevel::read).error().code ==
               ErrorCode::permissionDenied);
    CHECK (dispatcher.dispatch ("samples.rescan", nullptr, AccessLevel::read).ok());
}

TEST_CASE ("T-148 AC3 names with decomposed accents are found by composed text and the other way round", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const TempDir samples;
    const std::string decomposed = "Pro\xcc\x81"
                                   "bka.wav"; // o + U+0301
    const std::string composed = "Pr\xc3\xb3"
                                 "bka 2.wav";
    writeSample (samples.file (utf8 (decomposed.c_str())));
    writeSample (samples.file (utf8 (composed.c_str())));
    addAndScan (dispatcher, samples.path());

    const auto found = call (dispatcher, "samples.search",
                             {{"query", "PR\xc3\x93"
                                        "BKA"}}); // composed, upper case
    CHECK (found.at ("total") == 2);
    CHECK (search (dispatcher, {{"query", "pro\xcc\x81"
                                          "bka"}})
               .size() == 2);
    for (const auto& file : found.at ("files")) // the paths stay as they are on disk
        CHECK (juce::File (utf8 (file.at ("path").get<std::string>().c_str())).existsAsFile());
}

TEST_CASE ("T-148 foldCase does not depend on the C locale", "[samples]")
{
    CHECK (vibe::samples::foldCase ("Kick 01.WAV") == "kick 01.wav");
    // Polish, Czech, German, French, Greek, Cyrillic; signs and CJK stay.
    CHECK (vibe::samples::foldCase ("\xc4\x84\xc4\x86\xc4\x98\xc5\x81\xc5\x83\xc3\x93\xc5\x9a\xc5\xb9\xc5\xbb") ==
           "\xc4\x85\xc4\x87\xc4\x99\xc5\x82\xc5\x84\xc3\xb3\xc5\x9b\xc5\xba\xc5\xbc");
    CHECK (vibe::samples::foldCase ("\xc5\x98\xc3\x84\xc5\xb8\xce\xa9\xd0\x81\xd0\xaf") ==
           "\xc5\x99\xc3\xa4\xc3\xbf\xcf\x89\xd1\x91\xd1\x8f");
    CHECK (vibe::samples::foldCase ("\xc3\x97\xc3\xb7\xe9\x9f\xb3") == "\xc3\x97\xc3\xb7\xe9\x9f\xb3");

    // Decomposed letters are composed: Polish, two marks (Vietnamese), Cyrillic, kana, Hangul; others stay.
    CHECK (vibe::samples::foldCase ("Z\xcc\x87o\xcc\x81\xc5\x82w") == "\xc5\xbc\xc3\xb3\xc5\x82w");
    CHECK (vibe::samples::foldCase ("E\xcc\xa3\xcc\x82") == "\xe1\xbb\x87");
    CHECK (vibe::samples::foldCase ("\xd0\x98\xcc\x86") == "\xd0\xb9");
    CHECK (vibe::samples::foldCase ("\xe3\x81\x8b\xe3\x82\x99") == "\xe3\x81\x8c");
    CHECK (vibe::samples::foldCase ("\xe1\x84\x92\xe1\x85\xa1\xe1\x86\xab") == "\xed\x95\x9c");
    CHECK (vibe::samples::foldCase ("q\xcc\x81") == "q\xcc\x81");
}
