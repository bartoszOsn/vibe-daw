// T-099: app.getMcpInfo - the engine URL of the serving RPC server and the MCP server entry lookup
// (VIBE_MCP_SERVER override, then mcp-server/dist/main.js next to the executable, in a macOS bundle's Resources, or in
// a Vibe DAW source checkout above the executable; unmarked ancestors and filesystem roots are never accepted).
#include "support/TestEngine.h"
#include "vibe/McpInfo.h"
#include "vibe/app/AppOptions.h"
#include "vibe/app/McpInfoCheck.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/rpc/RpcServer.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

using nlohmann::json;
using vibe::commands::AccessLevel;
using vibe::commands::CommandDispatcher;

namespace
{
/** Creates <root>/<relative>/mcp-server/dist/main.js and returns it. */
juce::File makeEntry (const juce::File& root, const juce::String& relative)
{
    const auto entry = root.getChildFile (relative).getChildFile ("mcp-server/dist/main.js");
    REQUIRE (entry.getParentDirectory().createDirectory().wasOk());
    REQUIRE (entry.replaceWithText ("// test entry"));
    return entry;
}

/** Marks folder as the root of a Vibe DAW source checkout (pnpm-workspace.yaml + package.json named packageName). */
void markRepo (const juce::File& folder, const juce::String& packageName = "vibe-daw", bool workspace = true)
{
    REQUIRE (folder.createDirectory().wasOk());
    if (workspace)
        REQUIRE (folder.getChildFile ("pnpm-workspace.yaml").replaceWithText ("packages:\n  - ui\n"));
    REQUIRE (folder.getChildFile ("package.json")
                 .replaceWithText ("{ \"name\": \"" + packageName + "\", \"private\": true }"));
}

vibe::McpServerLookup lookupFrom (const juce::File& start, const juce::String& overridePath = {})
{
    vibe::McpServerLookup lookup;
    lookup.startFolder = start;
    lookup.overridePath = overridePath; // empty: no override, and the real environment is not read
    return lookup;
}

json getMcpInfo (CommandDispatcher& dispatcher, AccessLevel access = AccessLevel::full)
{
    const auto result = dispatcher.dispatch ("app.getMcpInfo", json::object(), access);
    INFO (result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}
} // namespace

TEST_CASE ("T-099 MCP server lookup finds mcp-server/dist/main.js in a marked Vibe DAW checkout above the executable "
           "(dev build)",
           "[app][mcp]")
{
    const vibe::test::TempDir dir;
    const auto entry = makeEntry (dir.path(), "repo");
    markRepo (dir.file ("repo"));
    const auto bin = dir.file ("repo/build/linux-debug/bin");
    REQUIRE (bin.createDirectory().wasOk());

    const auto location = vibe::findMcpServerEntry (lookupFrom (bin));
    REQUIRE (location.entry.has_value());
    CHECK (*location.entry == entry);
    CHECK (location.entry->getFullPathName() == entry.getFullPathName());
    CHECK (location.hint.empty());
}

TEST_CASE ("T-099 MCP server lookup prefers the nearest folder (a server bundled next to the executable)", "[app][mcp]")
{
    const vibe::test::TempDir dir;
    makeEntry (dir.path(), "repo");
    markRepo (dir.file ("repo"));
    const auto bundled = makeEntry (dir.path(), "repo/build/app");

    const auto location = vibe::findMcpServerEntry (lookupFrom (dir.file ("repo/build/app")));
    REQUIRE (location.entry.has_value());
    CHECK (*location.entry == bundled);
}

TEST_CASE ("T-099 MCP server lookup accepts a server bundled next to the executable without any repo marker",
           "[app][mcp]")
{
    const vibe::test::TempDir dir;
    const auto bundled = makeEntry (dir.path(), "Vibe DAW");

    const auto location = vibe::findMcpServerEntry (lookupFrom (dir.file ("Vibe DAW")));
    REQUIRE (location.entry.has_value());
    CHECK (*location.entry == bundled);
}

TEST_CASE ("T-099 MCP server lookup accepts a server in a macOS app bundle's Contents/Resources", "[app][mcp]")
{
    const vibe::test::TempDir dir;
    const auto bundled = makeEntry (dir.path(), "Vibe DAW.app/Contents/Resources");
    const auto exeFolder = dir.file ("Vibe DAW.app/Contents/MacOS");
    REQUIRE (exeFolder.createDirectory().wasOk());

    const auto location = vibe::findMcpServerEntry (lookupFrom (exeFolder));
    REQUIRE (location.entry.has_value());
    CHECK (*location.entry == bundled);

    // Only for the Contents/MacOS layout: a Resources folder next to an arbitrary executable folder is not searched.
    makeEntry (dir.path(), "other/Resources");
    const auto otherExe = dir.file ("other/bin");
    REQUIRE (otherExe.createDirectory().wasOk());
    CHECK_FALSE (vibe::findMcpServerEntry (lookupFrom (otherExe)).entry.has_value());
}

TEST_CASE ("T-099 MCP server lookup ignores mcp-server/dist/main.js in an ancestor without the Vibe DAW repo marker",
           "[app][mcp]")
{
    const vibe::test::TempDir dir;
    makeEntry (dir.path(), "planted"); // e.g. C:\mcp-server\dist\main.js or /tmp/mcp-server/dist/main.js
    const auto exeFolder = dir.file ("planted/x/bin");
    REQUIRE (exeFolder.createDirectory().wasOk());

    SECTION ("no marker at all")
    {
        const auto location = vibe::findMcpServerEntry (lookupFrom (exeFolder));
        CHECK_FALSE (location.entry.has_value());
        CHECK_FALSE (location.hint.empty());
    }
    SECTION ("package.json without pnpm-workspace.yaml")
    {
        markRepo (dir.file ("planted"), "vibe-daw", false);
        CHECK_FALSE (vibe::findMcpServerEntry (lookupFrom (exeFolder)).entry.has_value());
    }
    SECTION ("pnpm workspace of another project")
    {
        markRepo (dir.file ("planted"), "something-else");
        CHECK_FALSE (vibe::findMcpServerEntry (lookupFrom (exeFolder)).entry.has_value());
    }
    SECTION ("package.json that is not JSON")
    {
        markRepo (dir.file ("planted"));
        REQUIRE (dir.file ("planted/package.json").replaceWithText ("vibe-daw"));
        CHECK_FALSE (vibe::findMcpServerEntry (lookupFrom (exeFolder)).entry.has_value());
    }
    SECTION ("the marker in a different ancestor than the server does not count")
    {
        markRepo (dir.file ("planted/x"));
        CHECK_FALSE (vibe::findMcpServerEntry (lookupFrom (exeFolder)).entry.has_value());
    }
}

TEST_CASE ("T-100 MCP server lookup stops at the nearest marked Vibe DAW checkout even if its server is not built",
           "[app][mcp]")
{
    // An outer folder (e.g. a writable shared parent folder) with markers and a planted server, and a real
    // checkout below it whose mcp-server/dist was never built: the search must not continue past the checkout.
    const vibe::test::TempDir dir;
    makeEntry (dir.path(), "outer");
    markRepo (dir.file ("outer"));
    markRepo (dir.file ("outer/checkout"));
    const auto bin = dir.file ("outer/checkout/build/linux-debug/bin");
    REQUIRE (bin.createDirectory().wasOk());

    const auto location = vibe::findMcpServerEntry (lookupFrom (bin));
    CHECK_FALSE (location.entry.has_value());
    CHECK (location.hint.find ("pnpm --filter @vibe-daw/mcp-server build") != std::string::npos);

    // Once the checkout's own server is built, it is found.
    const auto built = makeEntry (dir.path(), "outer/checkout");
    const auto found = vibe::findMcpServerEntry (lookupFrom (bin));
    REQUIRE (found.entry.has_value());
    CHECK (*found.entry == built);
}

TEST_CASE ("T-099 MCP server lookup never accepts a filesystem or drive root", "[app][mcp]")
{
    // A root cannot be written by the test, so this checks that starting at (and walking up to) the root of the
    // temp folder's volume finds nothing and terminates; the root is skipped before any file is looked at.
    const vibe::test::TempDir dir;
    auto root = dir.path();
    while (root.getParentDirectory() != root)
        root = root.getParentDirectory();
    INFO (root.getFullPathName());

    const auto fromRoot = vibe::findMcpServerEntry (lookupFrom (root));
    CHECK_FALSE (fromRoot.entry.has_value());
    CHECK_FALSE (fromRoot.hint.empty());

    const auto deep = dir.file ("a/b/c/d/e/f/g/h/i/j/k/l");
    REQUIRE (deep.createDirectory().wasOk());
    CHECK_FALSE (vibe::findMcpServerEntry (lookupFrom (deep)).entry.has_value());
}

TEST_CASE ("T-099 MCP server lookup without a server returns a hint", "[app][mcp]")
{
    const vibe::test::TempDir dir;
    const auto location = vibe::findMcpServerEntry (lookupFrom (dir.path()));
    CHECK_FALSE (location.entry.has_value());
    CHECK (location.hint.find ("pnpm --filter @vibe-daw/mcp-server build") != std::string::npos);
    CHECK (location.hint.find ("VIBE_MCP_SERVER") != std::string::npos);
}

TEST_CASE ("T-099 VIBE_MCP_SERVER override wins and must be an existing absolute file", "[app][mcp]")
{
    const vibe::test::TempDir dir;
    const auto searched = makeEntry (dir.path(), "repo");
    const auto custom = makeEntry (dir.path(), "custom place");

    SECTION ("existing file")
    {
        const auto location = vibe::findMcpServerEntry (lookupFrom (dir.file ("repo"), custom.getFullPathName()));
        REQUIRE (location.entry.has_value());
        CHECK (*location.entry == custom);
    }
    SECTION ("missing file: no fallback to the search")
    {
        const auto missing = dir.file ("nowhere/main.js").getFullPathName();
        const auto location = vibe::findMcpServerEntry (lookupFrom (dir.file ("repo"), missing));
        CHECK_FALSE (location.entry.has_value());
        CHECK (location.hint.find ("does not exist") != std::string::npos);
        CHECK (searched.existsAsFile());
    }
    SECTION ("relative path")
    {
        const auto location = vibe::findMcpServerEntry (lookupFrom (dir.file ("repo"), "mcp-server/dist/main.js"));
        CHECK_FALSE (location.entry.has_value());
        CHECK (location.hint.find ("absolute") != std::string::npos);
    }
}

TEST_CASE ("T-099 app.getMcpInfo reports the RPC server's actual port and the MCP server path, read access, no project",
           "[app][mcp][commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine()); // no project.new: works without a project
    const auto entry = makeEntry (testEngine.tempDir().path(), "repo");
    markRepo (testEngine.tempDir().file ("repo"));
    dispatcher.context().mcpServerLookup() = lookupFrom (testEngine.tempDir().file ("repo/build/linux-debug/bin"));

    {
        const auto info = getMcpInfo (dispatcher);
        CHECK (info.at ("serverName") == "vibe-daw");
        CHECK (info.at ("nodeCommand") == "node");
        CHECK (info.at ("mcpServerPath") == entry.getFullPathName().toStdString());
        CHECK_FALSE (info.contains ("mcpServerHint"));
        CHECK_FALSE (info.contains ("engineUrl")); // not served over RPC
#if JUCE_WINDOWS
        CHECK (info.at ("platform") == "windows");
#elif JUCE_MAC
        CHECK (info.at ("platform") == "macos");
#else
        CHECK (info.at ("platform") == "linux");
#endif
    }

    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());
    REQUIRE (server.port() > 0);
    const auto served = getMcpInfo (dispatcher, AccessLevel::read);
    CHECK (served.at ("engineUrl") == "ws://127.0.0.1:" + std::to_string (server.port()));

    server.stop();
    CHECK_FALSE (getMcpInfo (dispatcher).contains ("engineUrl"));

    dispatcher.context().mcpServerLookup() = lookupFrom (testEngine.tempDir().file ("elsewhere"));
    const auto missing = getMcpInfo (dispatcher);
    CHECK_FALSE (missing.contains ("mcpServerPath"));
    CHECK (missing.at ("mcpServerHint").get<std::string>().find ("VIBE_MCP_SERVER") != std::string::npos);
}

TEST_CASE ("T-100 AC2 --smoke-test=mcp-info command line", "[app][mcp]")
{
    juce::StringArray args;
    args.add ("--smoke-test=mcp-info");
    const auto result = vibe::app::parseAppOptions (args);
    REQUIRE (result.options.has_value());
    CHECK (result.options->smokeTest);
    CHECK (result.options->smokeTestKind == vibe::app::SmokeTestKind::mcpInfo);
    CHECK (vibe::app::appUsage().find ("--smoke-test=mcp-info") != std::string::npos);

    juce::StringArray bogus;
    bogus.add ("--smoke-test=mcp");
    CHECK (vibe::app::parseAppOptions (bogus).error.find ("mcp-info") != std::string::npos);
}

TEST_CASE ("T-100 AC2 app root folder is the executable's folder, or the .app bundle on macOS", "[app][mcp]")
{
    const vibe::test::TempDir dir;
    CHECK (vibe::app::appRootFolder (dir.file ("Vibe DAW/Vibe DAW.exe")) == dir.file ("Vibe DAW"));
    CHECK (vibe::app::appRootFolder (dir.file ("x/Vibe DAW.app/Contents/MacOS/Vibe DAW")) ==
           dir.file ("x/Vibe DAW.app"));
    // Contents/MacOS outside an .app bundle: just the executable's folder.
    CHECK (vibe::app::appRootFolder (dir.file ("x/Contents/MacOS/tool")) == dir.file ("x/Contents/MacOS"));
}

TEST_CASE ("T-100 AC2 mcp-info smoke check passes only for an existing mcpServerPath inside the app folder",
           "[app][mcp]")
{
    const vibe::test::TempDir dir;
    const auto app = dir.file ("Vibe DAW");
    const auto bundled = makeEntry (dir.path(), "Vibe DAW");
    const auto outside = makeEntry (dir.path(), "repo");

    const auto pass =
        vibe::app::checkBundledMcpServer (json{{"mcpServerPath", bundled.getFullPathName().toStdString()}}, app);
    CHECK (pass.passed);
    CHECK (pass.message.find (bundled.getFullPathName().toStdString()) != std::string::npos);

    // macOS layout: the server in Contents/Resources lies inside the .app bundle.
    const auto macApp = dir.file ("Vibe DAW.app");
    const auto macEntry = makeEntry (dir.path(), "Vibe DAW.app/Contents/Resources");
    CHECK (vibe::app::checkBundledMcpServer (json{{"mcpServerPath", macEntry.getFullPathName().toStdString()}},
                                             vibe::app::appRootFolder (macApp.getChildFile ("Contents/MacOS/Vibe DAW")))
               .passed);

    const auto outsideCheck =
        vibe::app::checkBundledMcpServer (json{{"mcpServerPath", outside.getFullPathName().toStdString()}}, app);
    CHECK_FALSE (outsideCheck.passed);
    CHECK (outsideCheck.message.find ("not inside") != std::string::npos);

    const auto missing = vibe::app::checkBundledMcpServer (
        json{{"mcpServerPath", app.getChildFile ("gone/main.js").getFullPathName().toStdString()}}, app);
    CHECK_FALSE (missing.passed);
    CHECK (missing.message.find ("does not exist") != std::string::npos);

    const auto noPath = vibe::app::checkBundledMcpServer (json{{"mcpServerHint", "build it"}}, app);
    CHECK_FALSE (noPath.passed);
    CHECK (noPath.message.find ("build it") != std::string::npos);

    CHECK_FALSE (vibe::app::checkBundledMcpServer (json{{"mcpServerPath", "mcp-server/dist/main.js"}}, app).passed);
}
