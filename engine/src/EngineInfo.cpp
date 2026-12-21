#include "vibe/EngineInfo.h"

#include "vibe/Version.h"

#include <tracktion_engine/tracktion_engine.h>

#include <lame.h>

namespace vibe
{
std::string versionString()
{
    return version::string;
}

std::string dependencyVersions()
{
    const auto juceVersion = juce::SystemStats::getJUCEVersion().fromFirstOccurrenceOf ("v", false, false);
    // tracktion::Engine::getVersion() is hard-coded upstream and lags behind releases,
    // so the pinned version from CMake is reported instead.
    // LAME's version comes from the loaded libmp3lame shared library (T-092), not from a header.
    return (juce::String ("JUCE ") + juceVersion + ", Tracktion Engine " + version::tracktionEngine + ", LAME " +
            get_lame_short_version())
        .toStdString();
}
} // namespace vibe
