// Per-process temporary root for test binaries (T-018). See ProcessTempRoot.h.

#include "support/ProcessTempRoot.h"

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace vibe::test
{
namespace
{
namespace fs = std::filesystem;

juce::File toJuceFile (const fs::path& path)
{
    const auto utf8 = path.u8string();
    return juce::File (juce::String (juce::CharPointer_UTF8 (reinterpret_cast<const char*> (utf8.c_str()))));
}

unsigned long currentProcessId()
{
#if defined(_WIN32)
    return static_cast<unsigned long> (_getpid());
#else
    return static_cast<unsigned long> (getpid());
#endif
}

/** Creates `<system temp>/vibe-tests-<pid>-<random>`; create_directory fails if the name exists, so the folder
    is never shared with another process. Deletes the folder again when destroyed. */
class Root final
{
public:
    Root()
    {
        std::random_device entropy;
        for (int attempt = 0; attempt < 100; ++attempt)
        {
            char name[64];
            std::snprintf (name, sizeof (name), "vibe-tests-%lu-%08x%08x", currentProcessId(), entropy(), entropy());
            const auto candidate = baseDir / name;

            std::error_code error;
            if (fs::create_directory (candidate, error))
            {
                path = candidate;
                folder = toJuceFile (path);
                return;
            }
        }

        const auto base = baseDir.u8string();
        std::fprintf (stderr,
                      "Cannot create a per-process temp folder in %s\n",
                      reinterpret_cast<const char*> (base.c_str()));
        std::abort();
    }

    ~Root() { remove(); }

    Root (const Root&) = delete;
    Root& operator= (const Root&) = delete;

    void remove()
    {
        std::error_code ignored;
        fs::remove_all (path, ignored);
    }

    const juce::File& file() const noexcept { return folder; }
    const fs::path& nativePath() const noexcept { return path; }

private:
    fs::path baseDir = fs::temp_directory_path();
    fs::path path;
    juce::File folder;
};

const juce::File& systemTempBeforeRedirect()
{
    static const juce::File dir = toJuceFile (fs::temp_directory_path());
    return dir;
}

Root& root()
{
    (void)systemTempBeforeRedirect(); // read the system temp dir before TMPDIR points into the root
    static Root instance;
    return instance;
}

/** Sets an environment variable to a path. On Windows the wide-char API is used so that non-ASCII paths (for
    example a user name with Polish letters) survive; elsewhere the native narrow path is already UTF-8. */
void setEnv (const fs::path& name, const fs::path& value)
{
#if defined(_WIN32)
    _wputenv_s (name.c_str(), value.c_str());
#else
    setenv (name.c_str(), value.c_str(), 1);
#endif
}

/** Redirects TMPDIR / TMP / TEMP to the per-process root before any test runs, so that everything that asks
    the OS or JUCE for "the temp directory" (juce::File::tempDirectory on Linux and Windows, child processes)
    stays inside it. Removes the root when the run ends. */
class ProcessTempRootListener final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting (const Catch::TestRunInfo&) override
    {
        const auto& path = root().nativePath();
        for (const auto* name : {"TMPDIR", "TMP", "TEMP"})
            setEnv (fs::path (name), path);
    }

    void testRunEnded (const Catch::TestRunStats&) override { root().remove(); }
};
} // namespace

const juce::File& systemTempDirectory()
{
    return systemTempBeforeRedirect();
}

const juce::File& processTempRoot()
{
    return root().file();
}
} // namespace vibe::test

CATCH_REGISTER_LISTENER (vibe::test::ProcessTempRootListener)
