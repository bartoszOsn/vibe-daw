#include "vibe/Paths.h"

#include <memory>
#include <vector>

#if JUCE_WINDOWS
#include <process.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace vibe
{
namespace
{
#if JUCE_MAC || JUCE_WINDOWS
/** The absolute path in environment variable `name`, or an empty File if it is unset or not absolute. */
juce::File absolutePathFromEnvironment (const char* name)
{
    const auto value = juce::SystemStats::getEnvironmentVariable (name, {});
    return value.isNotEmpty() && juce::File::isAbsolutePath (value) ? juce::File (value) : juce::File();
}
#endif
} // namespace

juce::File temporaryDirectory()
{
#if JUCE_MAC
    if (const auto folder = absolutePathFromEnvironment ("TMPDIR"); folder.isDirectory())
        return folder;
#endif
    return juce::File::getSpecialLocation (juce::File::tempDirectory);
}

juce::File userApplicationDataDirectory()
{
#if JUCE_MAC
    if (const auto home = absolutePathFromEnvironment ("HOME"); home.isDirectory())
        return home.getChildFile ("Library");
#elif JUCE_WINDOWS
    if (const auto appData = absolutePathFromEnvironment ("APPDATA"); appData != juce::File())
        return appData;
#endif
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
}

juce::int64 currentProcessId()
{
#if JUCE_WINDOWS
    return _getpid();
#else
    return getpid();
#endif
}

#if !JUCE_WINDOWS
namespace
{
/** Where juce::InterProcessLock may keep the file of the lock `name`. */
std::vector<juce::File> lockFileCandidates (const juce::String& name)
{
#if JUCE_MAC
    return {juce::File ("~/Library/Caches/com.juce.locks").getChildFile (name),
            juce::File ("/tmp/com.juce.locks").getChildFile (name)};
#else
    const juce::File varTmp ("/var/tmp");
    return {(varTmp.isDirectory() ? varTmp : juce::File ("/tmp")).getChildFile (name)};
#endif
}

/** Locks an existing file as juce::InterProcessLock does; the lock ends with this object. */
class ExistingFileLock final
{
public:
    explicit ExistingFileLock (const juce::File& file)
        : handle (open (file.getFullPathName().toRawUTF8(), O_RDWR | O_CLOEXEC))
    {
        struct flock request = {};
        request.l_whence = SEEK_SET;
        request.l_type = F_WRLCK;
        held = handle >= 0 && fcntl (handle, F_SETLK, &request) == 0;
    }
    ~ExistingFileLock()
    {
        if (handle >= 0)
            close (handle); // also releases the lock
    }
    ExistingFileLock (const ExistingFileLock&) = delete;
    ExistingFileLock& operator= (const ExistingFileLock&) = delete;

    [[nodiscard]] bool isHeld() const noexcept { return held; }

private:
    int handle;
    bool held = false;
};
} // namespace
#endif

void deleteLockFile (const juce::String& name)
{
#if JUCE_WINDOWS
    juce::ignoreUnused (name);
#else
    for (const auto& file : lockFileCandidates (name))
        file.deleteFile();
#endif
}

bool runWithAbandonedLock (const juce::String& name, const std::function<void()>& action)
{
#if JUCE_WINDOWS
    juce::InterProcessLock lock (name); // a named mutex, which the system frees when its process ends
    if (!lock.enter (0))
        return false;
    action();
    lock.exit();
    return true;
#else
    std::vector<std::unique_ptr<ExistingFileLock>> locks;
    for (const auto& file : lockFileCandidates (name))
        if (file.exists())
        {
            locks.push_back (std::make_unique<ExistingFileLock> (file));
            if (!locks.back()->isHeld())
                return false;
        }
    if (locks.empty())
        return false;
    action();
    deleteLockFile (name);
    return true;
#endif
}
} // namespace vibe
