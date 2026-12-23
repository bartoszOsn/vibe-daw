// T-018: every test process keeps its temp and settings files in its own folder below the system temp
// directory, so parallel `ctest -j` runs never share a file.

#include "support/ProcessTempRoot.h"
#include "support/TestEngine.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

using vibe::test::processTempRoot;
using vibe::test::systemTempDirectory;

TEST_CASE ("T-018 AC2 the per-process temp root is a fresh folder directly inside the system temp directory",
           "[test-support]")
{
    const auto& root = processTempRoot();
    CHECK (root.isDirectory());
    CHECK (root.getParentDirectory() == systemTempDirectory());
    CHECK (root.getFileName().startsWith ("vibe-tests-"));
}

TEST_CASE ("T-018 AC1 temp environment of the test process points at its private root", "[test-support]")
{
    for (const auto* name : {"TMPDIR", "TMP", "TEMP"})
    {
        INFO (name);
        const auto* value = std::getenv (name);
        REQUIRE (value != nullptr);
        CHECK (juce::File (juce::String (value)) == processTempRoot());
    }

#if !JUCE_MAC
    // On Linux and Windows JUCE derives its temp directory from TMPDIR / TMP; on macOS it is a cache folder in
    // the user's Library, which is why TempDir does not use it.
    CHECK (juce::File::getSpecialLocation (juce::File::tempDirectory) == processTempRoot());
#endif
}

TEST_CASE ("T-018 AC1 TempDir folders are unique and inside the per-process root", "[test-support]")
{
    const vibe::test::TempDir first;
    const vibe::test::TempDir second;

    CHECK (first.path().isDirectory());
    CHECK (second.path().isDirectory());
    CHECK (first.path() != second.path());
    CHECK (first.path().isAChildOf (processTempRoot()));
    CHECK (second.path().isAChildOf (processTempRoot()));

    juce::File removed;
    {
        const vibe::test::TempDir scoped;
        removed = scoped.path();
        CHECK (scoped.file ("x.txt").replaceWithText ("x"));
    }
    CHECK_FALSE (removed.exists());
}

TEST_CASE ("T-018 AC2 TestEngine settings and Tracktion temp files stay inside the per-process root",
           "[test-support][engine]")
{
    vibe::test::TestEngine testEngine;
    auto& engine = testEngine.engine();

    CHECK (engine.getPropertyStorage().getAppPrefsFolder().isAChildOf (processTempRoot()));
    CHECK (engine.getPropertyStorage().getAppCacheFolder().isAChildOf (processTempRoot()));
    CHECK (engine.getTemporaryFileManager().getTempDirectory().isAChildOf (processTempRoot()));
    CHECK (testEngine.tempDir().path().isAChildOf (processTempRoot()));
}
