// T-103: the engine's temp and application data folders follow TMPDIR and HOME / APPDATA on every platform, so an
// engine started with its own environment (tests, T-018) keeps its files apart. JUCE's macOS folders and its
// Windows application data folder ignore the environment.

#include "support/ProcessTempRoot.h"
#include "support/TestEngine.h"
#include "vibe/Paths.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <optional>
#include <string>

using vibe::test::processTempRoot;

namespace
{
/** Sets an environment variable for the scope and restores the previous value. */
class ScopedEnvironment final
{
public:
    ScopedEnvironment (const char* variableName, const std::string& value)
        : name (variableName)
    {
        if (const auto* old = std::getenv (name))
            previous = old;
        set (value.c_str());
    }

    ~ScopedEnvironment() { set (previous ? previous->c_str() : nullptr); }

    ScopedEnvironment (const ScopedEnvironment&) = delete;
    ScopedEnvironment& operator= (const ScopedEnvironment&) = delete;

private:
    void set (const char* value) const
    {
#if defined(_WIN32)
        _putenv_s (name, value != nullptr ? value : ""); // "" removes the variable
#else
        if (value != nullptr)
            setenv (name, value, 1);
        else
            unsetenv (name);
#endif
    }

    const char* name;
    std::optional<std::string> previous;
};
} // namespace

TEST_CASE ("T-103 vibe::temporaryDirectory is the TMPDIR of the process", "[paths]")
{
    // ProcessTempRoot points TMPDIR / TMP / TEMP at this process's private folder.
    CHECK (vibe::temporaryDirectory() == processTempRoot());

#if JUCE_MAC
    // A TMPDIR that is not an existing absolute folder falls back to JUCE's folder (~/Library/Caches/<exe>).
    const ScopedEnvironment relative ("TMPDIR", "relative/tmp");
    CHECK (vibe::temporaryDirectory() == juce::File::getSpecialLocation (juce::File::tempDirectory));
#endif
}

TEST_CASE ("T-103 vibe::userApplicationDataDirectory follows HOME / APPDATA", "[paths]")
{
    const vibe::test::TempDir home;
#if JUCE_WINDOWS
    const auto appData = home.path().getChildFile ("AppData").getChildFile ("Roaming");
    const ScopedEnvironment scoped ("APPDATA", appData.getFullPathName().toStdString());
    CHECK (vibe::userApplicationDataDirectory() == appData);
#else
    const ScopedEnvironment scoped ("HOME", home.path().getFullPathName().toStdString());
#if JUCE_MAC
    CHECK (vibe::userApplicationDataDirectory() == home.path().getChildFile ("Library"));
#else
    // JUCE already honours HOME (and XDG_CONFIG_HOME) on Linux.
    CHECK (vibe::userApplicationDataDirectory() ==
           juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory));
#endif
#endif
}
