// T-039: plugin scanning (in scanner child processes) and the plugin catalogue (plugins.scan, plugins.list).
// AC1: scanning the test plugin folder lists VibeTestSynth as instrument and VibeTestGain as effect.
// AC2: scanning a folder with VibeTestCrash completes, the engine keeps working, the plugin is reported in `failed`.
// AC3: after an engine restart with the same settings folder plugins.list still has the plugins without a rescan.
// The RPC-level versions of AC1-AC3 (a real vibe-engine process) are in tests/rpc/test_plugins.py.
//
// The scanner child is the vibe-engine executable (VIBE_ENGINE_EXE): this test binary has no scan-worker mode.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/plugins/PluginCatalogue.h"
#include "vibe/plugins/PluginScanner.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <regex>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;
using vibe::test::TempDir;

namespace
{
/** Built-in devices plugins.list reports before the scanned plugins (the synth, T-046 effects, ...). */
std::size_t builtins()
{
    const auto& types = vibe::model::builtinDeviceTypes();
    return static_cast<std::size_t> (
        std::count_if (types.begin(), types.end(), [] (const auto& type) { return type.inCatalogue; })); // T-138
}
} // namespace

namespace
{
juce::File testPluginsDir()
{
    return juce::File (juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR));
}

juce::File crashPluginsDir()
{
    return juce::File (juce::String::fromUTF8 (VIBE_TEST_CRASH_PLUGINS_DIR));
}

juce::File engineExecutable()
{
    return juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

/** A dispatcher whose plugins.scan uses vibe-engine as its scanner child. */
void useEngineAsScanner (CommandDispatcher& dispatcher)
{
    REQUIRE (engineExecutable().existsAsFile());
    dispatcher.context().pluginScanner().workerExecutable = engineExecutable();
}

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

/** The entry named `name` in a plugin array, or null. */
json findByName (const json& plugins, const std::string& name)
{
    for (const auto& plugin : plugins)
        if (plugin.at ("name") == name)
            return plugin;
    return nullptr;
}

/** Checks a scanned VST3 entry of the catalogue. */
void checkVst3Entry (const json& plugin, const std::string& category, const juce::File& bundle)
{
    INFO (plugin.dump());
    REQUIRE (plugin.is_object());
    CHECK (std::regex_match (plugin.at ("id").get<std::string>(), std::regex ("vst3:[0-9a-f]{8}")));
    CHECK (plugin.at ("format") == "vst3");
    CHECK (plugin.at ("category") == category);
    CHECK (plugin.at ("builtIn") == false);
    CHECK (plugin.at ("vendor") == "Vibe DAW");
    CHECK (plugin.at ("path") == pathOf (bundle));
}

/** Copies the two working test plugin bundles into `folder`. */
void copyTestPlugins (const juce::File& folder)
{
    for (const auto* name : {"VibeTestSynth.vst3", "VibeTestGain.vst3"})
        REQUIRE (testPluginsDir().getChildFile (name).copyDirectoryTo (folder.getChildFile (name)));
}
} // namespace

TEST_CASE ("T-039 AC1 scanning the test plugin folder lists VibeTestSynth as instrument and VibeTestGain as effect",
           "[plugins][vst3]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    useEngineAsScanner (dispatcher);

    const auto scanned = call (dispatcher, "plugins.scan", {{"paths", {pathOf (testPluginsDir())}}});
    CHECK (scanned.at ("scannedPaths") == json::array ({pathOf (testPluginsDir())}));
    CHECK (scanned.at ("failed") == json::array());
    REQUIRE (scanned.at ("plugins").size() == 2);
    checkVst3Entry (findByName (scanned.at ("plugins"), "VibeTestGain"), "effect",
                    testPluginsDir().getChildFile ("VibeTestGain.vst3"));
    checkVst3Entry (findByName (scanned.at ("plugins"), "VibeTestSynth"), "instrument",
                    testPluginsDir().getChildFile ("VibeTestSynth.vst3"));
    CHECK (scanned.at ("plugins")[0].at ("name") == "VibeTestGain"); // sorted by name

    // plugins.list: the built-in devices first (the synth, the sampler (T-045), then the built-in effects, T-046), then
    // the scanned plugins by name; no project is needed.
    REQUIRE (dispatcher.context().project() == nullptr);
    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    REQUIRE (plugins.size() == builtins() + 2);
    CHECK (plugins[0] == json ({{"id", "synth"},
                                {"name", "Synth"},
                                {"vendor", "Vibe DAW"},
                                {"format", "builtin"},
                                {"category", "instrument"},
                                {"builtIn", true}}));
    for (std::size_t i = 0; i < builtins(); ++i)
        CHECK (plugins[i].at ("builtIn") == true);
    CHECK (plugins[builtins()] == scanned.at ("plugins")[0]);
    CHECK (plugins[builtins() + 1] == scanned.at ("plugins")[1]);
    CHECK (plugins[builtins()].at ("id") != plugins[builtins() + 1].at ("id"));

    // Scanning the same folder again changes nothing.
    CHECK (call (dispatcher, "plugins.scan", {{"paths", {pathOf (testPluginsDir())}}}) == scanned);
    CHECK (call (dispatcher, "plugins.list").at ("plugins") == plugins);
}

TEST_CASE ("T-039 AC1 a single .vst3 bundle can be scanned", "[plugins][vst3]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    useEngineAsScanner (dispatcher);

    const auto bundle = testPluginsDir().getChildFile ("VibeTestSynth.vst3");
    const auto scanned = call (dispatcher, "plugins.scan", {{"paths", {pathOf (bundle)}}});
    REQUIRE (scanned.at ("plugins").size() == 1);
    checkVst3Entry (scanned.at ("plugins")[0], "instrument", bundle);
}

TEST_CASE ("T-039 AC2 a crashing plugin is reported in failed; the scan completes and the engine keeps working",
           "[plugins][vst3]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    useEngineAsScanner (dispatcher);

    const auto crashBundle = crashPluginsDir().getChildFile ("VibeTestCrash.vst3");
    REQUIRE (crashBundle.isDirectory());

    // The crash folder first: plugins after the crashing one are still scanned.
    const auto scanned =
        call (dispatcher, "plugins.scan", {{"paths", {pathOf (crashPluginsDir()), pathOf (testPluginsDir())}}});
    INFO (scanned.dump());
    REQUIRE (scanned.at ("failed").size() == 1);
    CHECK (scanned.at ("failed")[0].at ("path") == pathOf (crashBundle));
    CHECK_THAT (scanned.at ("failed")[0].at ("reason").get<std::string>(),
                Catch::Matchers::ContainsSubstring ("crashed"));
    CHECK (scanned.at ("plugins").size() == 2);

    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    CHECK (findByName (plugins, "VibeTestCrash").is_null());
    CHECK (plugins.size() == builtins() + 2);

    // This process (the engine) is unaffected and keeps executing commands.
    call (dispatcher, "project.new");
    call (dispatcher, "track.create", {{"kind", "midi"}});
    CHECK (call (dispatcher, "track.list").at ("tracks").size() == 1);
}

TEST_CASE ("T-039 AC3 the catalogue survives an engine restart with the same settings folder, without rescanning",
           "[plugins][vst3]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir settings;
    const TempDir plugins;
    copyTestPlugins (plugins.path());

    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();

    json listed;
    {
        vibe::EngineHost host (options);
        CommandDispatcher dispatcher (host.engine());
        useEngineAsScanner (dispatcher);
        CHECK (call (dispatcher, "plugins.scan", {{"paths", {pathOf (plugins.path())}}}).at ("plugins").size() == 2);
        listed = call (dispatcher, "plugins.list").at ("plugins");
        REQUIRE (listed.size() == builtins() + 2);

        // Flushed to disk at once (a crash or kill of the engine right after the scan keeps it).
        const auto settingsFile = settings.path().getChildFile ("Settings.xml");
        REQUIRE (settingsFile.existsAsFile());
        CHECK (settingsFile.loadFileAsString().contains ("VibeTestSynth"));
        pumpMessageLoop();
    }

    // The plugin files are gone: anything the restarted engine lists comes from the settings, not from a scan.
    REQUIRE (plugins.path().deleteRecursively());
    REQUIRE (plugins.path().createDirectory());

    vibe::EngineHost restarted (options);
    CommandDispatcher dispatcher (restarted.engine());
    CHECK (call (dispatcher, "plugins.list").at ("plugins") == listed);
    CHECK (vibe::plugins::searchPaths (restarted.engine()) == std::vector<juce::File>{plugins.path()});
}

TEST_CASE ("T-039 plugins.scan without paths scans the remembered folders; rescans drop plugins that are gone",
           "[plugins][vst3]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    useEngineAsScanner (dispatcher);
    const TempDir folder;
    copyTestPlugins (folder.path());

    call (dispatcher, "plugins.scan", {{"paths", {pathOf (folder.path())}}});
    CHECK (call (dispatcher, "plugins.list").at ("plugins").size() == builtins() + 2);

    // The gain plugin is uninstalled: a rescan of its folder removes it, other entries stay.
    REQUIRE (folder.file ("VibeTestGain.vst3").deleteRecursively());
    const auto rescanned = call (dispatcher, "plugins.scan");
    // The system VST3 folders may hold other plugins; the remembered folder is scanned after them.
    CHECK (rescanned.at ("scannedPaths").back() == pathOf (folder.path()));
    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    CHECK (findByName (plugins, "VibeTestGain").is_null());
    checkVst3Entry (findByName (plugins, "VibeTestSynth"), "instrument", folder.file ("VibeTestSynth.vst3"));
}

TEST_CASE ("T-039 plugins.scan validates every path before scanning", "[plugins]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    useEngineAsScanner (dispatcher);
    const TempDir folder;
    const auto missing = folder.file ("missing");

    struct Case
    {
        json paths;
        ErrorCode code;
        json data;
    };
    for (const auto& [paths, code, data] :
         {Case{json::array ({pathOf (testPluginsDir()), "relative/plugins"}), ErrorCode::invalidParams,
               json{{"path", "params.paths[1]"}}},
          Case{json::array ({""}), ErrorCode::invalidParams, json{{"path", "params.paths[0]"}}},
          Case{json::array ({"~/.vst3"}), ErrorCode::invalidParams, json{{"path", "params.paths[0]"}}},
          Case{json::array ({pathOf (testPluginsDir()), pathOf (missing)}), ErrorCode::notFound,
               json{{"path", pathOf (missing)}}},
          Case{json::array ({1}), ErrorCode::invalidParams, json{{"path", "params.paths[0]"}}}})
    {
        const auto result = dispatcher.dispatch ("plugins.scan", {{"paths", paths}});
        INFO (paths.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        CHECK (result.error().data == data);
    }

    // Nothing was scanned or remembered.
    CHECK (call (dispatcher, "plugins.list").at ("plugins").size() == builtins());
    CHECK (vibe::plugins::searchPaths (testEngine.engine()).empty());
}

TEST_CASE ("T-039 plugins.scan is mutating and plugins.list is not (ADR-021)", "[plugins][access]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    CHECK (dispatcher.isMutating ("plugins.scan"));
    CHECK_FALSE (dispatcher.isMutating ("plugins.list"));
}

#if !JUCE_WINDOWS
TEST_CASE ("T-039 scanner child processes that fail, crash or hang are reported, not fatal", "[plugins]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir folder;
    const auto bundle = testPluginsDir().getChildFile ("VibeTestGain.vst3").getFullPathName();

    const auto script = [&folder] (const juce::String& name, const juce::String& body)
    {
        const auto file = folder.file (name);
        REQUIRE (file.replaceWithText ("#!/bin/sh\n" + body + "\n", false, false, "\n"));
        REQUIRE (file.setExecutePermission (true));
        return file;
    };

    vibe::plugins::ScannerOptions options;

    SECTION ("a child that exits without a result")
    {
        options.workerExecutable = script ("exit3.sh", "exit 3");
        const auto result = vibe::plugins::scanFileInChildProcess ("VST3", bundle, options);
        CHECK_FALSE (result.ok());
        CHECK (result.failure == "the plugin crashed the scanner process (exit code 3)");
    }

    SECTION ("a child killed by a signal")
    {
        options.workerExecutable = script ("segv.sh", "kill -SEGV $$");
        const auto result = vibe::plugins::scanFileInChildProcess ("VST3", bundle, options);
        CHECK (result.failure == "the plugin crashed the scanner process");
    }

    SECTION ("a hanging child is killed after the timeout")
    {
        options.workerExecutable = script ("hang.sh", "exec sleep 30");
        options.timeoutMilliseconds = 300;
        const auto start = juce::Time::getMillisecondCounterHiRes();
        const auto result = vibe::plugins::scanFileInChildProcess ("VST3", bundle, options);
        CHECK (juce::Time::getMillisecondCounterHiRes() - start < 10000.0);
        CHECK (result.failure == "timed out after 1 s (the scanner process was killed)");
        CHECK (result.timedOut);
    }

    SECTION ("a missing scanner executable")
    {
        options.workerExecutable = folder.file ("missing");
        const auto result = vibe::plugins::scanFileInChildProcess ("VST3", bundle, options);
        CHECK_THAT (result.failure, Catch::Matchers::StartsWith ("the scanner executable was not found"));
    }
}
#endif

TEST_CASE ("T-039 the scan worker mode needs its exact arguments", "[plugins]")
{
    using vibe::plugins::runScanWorkerIfRequested;
    CHECK (runScanWorkerIfRequested ({}) == -1);
    CHECK (runScanWorkerIfRequested ({"--headless"}) == -1);
    CHECK (runScanWorkerIfRequested ({vibe::plugins::scanWorkerFlag}) == 2);
    CHECK (runScanWorkerIfRequested ({vibe::plugins::scanWorkerFlag, "VST3", "x.vst3", "relative.xml"}) == 2);
    const auto output = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("x.xml");
    CHECK (runScanWorkerIfRequested (
               {vibe::plugins::scanWorkerFlag, "VST3", "x.vst3", output.getFullPathName(), "soon"}) == 2);
    CHECK (runScanWorkerIfRequested (
               {vibe::plugins::scanWorkerFlag, "VST3", "x.vst3", output.getFullPathName(), "1", "extra"}) == 2);
}

TEST_CASE ("T-039 review 2 the default scan budget answers well within the MCP request timeout", "[plugins]")
{
    const vibe::plugins::ScannerOptions defaults;
    CHECK (defaults.timeoutMilliseconds == 15000);
    CHECK (defaults.deadlineMilliseconds == 40000);
    // The MCP server gives up after 55 s; a scan ends by the deadline plus at most the kill wait (5 s).
    CHECK (defaults.deadlineMilliseconds + 5000 < 55000);
    CHECK (defaults.timeoutMilliseconds <= defaults.deadlineMilliseconds);
}

TEST_CASE ("T-039 review 5 plugins.scan refuses a filesystem root", "[plugins]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    auto top = juce::File::getSpecialLocation (juce::File::tempDirectory);
    while (top.getParentDirectory() != top)
        top = top.getParentDirectory();

    const auto result = dispatcher.dispatch ("plugins.scan", {{"paths", {pathOf (testPluginsDir()), pathOf (top)}}});
    INFO (result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::invalidParams);
    CHECK (result.error().data == json{{"path", "params.paths[1]"}});
    CHECK (vibe::plugins::searchPaths (testEngine.engine()).empty());
}

TEST_CASE ("T-039 review 6 a scan without paths drops the entries of remembered folders that no longer exist",
           "[plugins][vst3]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    useEngineAsScanner (dispatcher);
    TempDir parent;
    const auto folder = parent.file ("vst3");
    REQUIRE (folder.createDirectory());
    copyTestPlugins (folder);

    call (dispatcher, "plugins.scan", {{"paths", {pathOf (folder)}}});
    REQUIRE (call (dispatcher, "plugins.list").at ("plugins").size() == builtins() + 2);

    REQUIRE (folder.deleteRecursively());
    const auto rescanned = call (dispatcher, "plugins.scan");
    for (const auto& path : rescanned.at ("scannedPaths"))
        CHECK (path != pathOf (folder)); // not searched, only purged
    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    CHECK (findByName (plugins, "VibeTestSynth").is_null());
    CHECK (findByName (plugins, "VibeTestGain").is_null());
    // Still remembered (it may be a drive that is not connected right now).
    CHECK (vibe::plugins::searchPaths (testEngine.engine()) == std::vector<juce::File>{folder});
}

#if !JUCE_WINDOWS
TEST_CASE ("T-039 review 2 a scan stops at its deadline, reports the remaining files and a later call continues",
           "[plugins][vst3]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    useEngineAsScanner (dispatcher);
    const TempDir folder;
    copyTestPlugins (folder.path());
    const auto gain = pathOf (folder.file ("VibeTestGain.vst3"));
    const auto synth = pathOf (folder.file ("VibeTestSynth.vst3"));

    // A complete scan first: both plugins are in the catalogue and the folder is remembered.
    const auto full = call (dispatcher, "plugins.scan", {{"paths", {pathOf (folder.path())}}});
    CHECK (full.at ("complete") == true);
    CHECK (full.at ("remaining") == json::array());
    REQUIRE (call (dispatcher, "plugins.list").at ("plugins").size() == builtins() + 2);

    // Every scanner child now hangs (a shell-script stand-in). Per file 500 ms, the whole call 800 ms: the first
    // file (VibeTestGain) uses its full timeout and fails; the second gets only the time left (or none), so it is
    // not a failure but `remaining`.
    const auto hang = folder.file ("hang.sh");
    REQUIRE (hang.replaceWithText ("#!/bin/sh\nexec sleep 30\n", false, false, "\n"));
    REQUIRE (hang.setExecutePermission (true));
    auto& options = dispatcher.context().pluginScanner();
    options.workerExecutable = hang;
    options.timeoutMilliseconds = 500;
    options.deadlineMilliseconds = 800;

    const auto start = juce::Time::getMillisecondCounterHiRes();
    const auto partial = call (dispatcher, "plugins.scan", {{"paths", {pathOf (folder.path())}}});
    const auto elapsed = juce::Time::getMillisecondCounterHiRes() - start;
    INFO (partial.dump());
    CHECK (elapsed < 5000.0);
    CHECK (partial.at ("complete") == false);
    CHECK (partial.at ("remaining") == json::array ({synth}));
    REQUIRE (partial.at ("failed").size() == 1);
    CHECK (partial.at ("failed")[0].at ("path") == gain);
    CHECK_THAT (partial.at ("failed")[0].at ("reason").get<std::string>(), Catch::Matchers::StartsWith ("timed out"));
    CHECK (partial.at ("plugins") == json::array());

    // The failed file left the catalogue; the file not reached keeps its entry.
    auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    CHECK (findByName (plugins, "VibeTestGain").is_null());
    checkVst3Entry (findByName (plugins, "VibeTestSynth"), "instrument", folder.file ("VibeTestSynth.vst3"));

    // Continue with paths = remaining (working scanner, default limits).
    options = vibe::plugins::ScannerOptions{};
    useEngineAsScanner (dispatcher);
    const auto continued = call (dispatcher, "plugins.scan", {{"paths", partial.at ("remaining")}});
    CHECK (continued.at ("complete") == true);
    CHECK (continued.at ("remaining") == json::array());
    CHECK (continued.at ("failed") == json::array());
    REQUIRE (continued.at ("plugins").size() == 1);
    checkVst3Entry (continued.at ("plugins")[0], "instrument", folder.file ("VibeTestSynth.vst3"));
    // The bundle lies inside the remembered folder, so it is not remembered on its own.
    CHECK (vibe::plugins::searchPaths (testEngine.engine()) == std::vector<juce::File>{folder.path()});
}

TEST_CASE ("T-039 review 2 a scan with no time left reports every file as remaining", "[plugins][vst3]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    useEngineAsScanner (dispatcher);
    dispatcher.context().pluginScanner().deadlineMilliseconds = 0;

    const auto scanned = call (dispatcher, "plugins.scan", {{"paths", {pathOf (testPluginsDir())}}});
    CHECK (scanned.at ("complete") == false);
    CHECK (scanned.at ("remaining") == json::array ({pathOf (testPluginsDir().getChildFile ("VibeTestGain.vst3")),
                                                     pathOf (testPluginsDir().getChildFile ("VibeTestSynth.vst3"))}));
    CHECK (scanned.at ("failed") == json::array());
    CHECK (scanned.at ("plugins") == json::array());
}
#endif

#if JUCE_LINUX
TEST_CASE ("T-039 review 1 a hanging scan worker ends itself when its watchdog limit passes", "[plugins]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir folder;
    const auto bundle =
        juce::File (juce::String::fromUTF8 (VIBE_TEST_HANG_PLUGINS_DIR)).getChildFile ("VibeTestHang.vst3");
    REQUIRE (bundle.isDirectory());

    // Started directly (not through scanFileInChildProcess), so no parent kills it: only the watchdog can end it.
    juce::ChildProcess worker;
    const auto start = juce::Time::getMillisecondCounterHiRes();
    REQUIRE (
        worker.start (juce::StringArray{engineExecutable().getFullPathName(), vibe::plugins::scanWorkerFlag, "VST3",
                                        bundle.getFullPathName(), folder.file ("out.xml").getFullPathName(), "1000"},
                      0));
    const bool finished = worker.waitForProcessToFinish (20000);
    if (!finished)
        worker.kill();
    REQUIRE (finished);
    CHECK (juce::Time::getMillisecondCounterHiRes() - start >= 900.0);
    CHECK (worker.getExitCode() == static_cast<juce::uint32> (vibe::plugins::scanWorkerWatchdogExitCode));
    CHECK_FALSE (folder.file ("out.xml").existsAsFile());
}

TEST_CASE ("T-039 review 1 a hanging plugin is reported as timed out", "[plugins]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const auto bundle =
        juce::File (juce::String::fromUTF8 (VIBE_TEST_HANG_PLUGINS_DIR)).getChildFile ("VibeTestHang.vst3");
    vibe::plugins::ScannerOptions options;
    options.workerExecutable = engineExecutable();
    options.timeoutMilliseconds = 1000;
    const auto result = vibe::plugins::scanFileInChildProcess ("VST3", bundle.getFullPathName(), options);
    CHECK (result.timedOut);
    CHECK (result.failure == "timed out after 1 s (the scanner process was killed)");
}
#endif
