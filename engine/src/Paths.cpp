#include "vibe/Paths.h"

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

void deleteLockFile (const juce::String& name)
{
#if JUCE_MAC
    juce::File ("~/Library/Caches/com.juce.locks").getChildFile (name).deleteFile();
    juce::File ("/tmp/com.juce.locks").getChildFile (name).deleteFile();
#elif JUCE_LINUX || JUCE_BSD
    juce::File tempFolder ("/var/tmp");
    if (!tempFolder.isDirectory())
        tempFolder = juce::File ("/tmp");
    tempFolder.getChildFile (name).deleteFile();
#else
    juce::ignoreUnused (name);
#endif
}
} // namespace vibe
