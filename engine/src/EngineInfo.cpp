#include "vibe/EngineInfo.h"

#include "vibe/Version.h"

#include <tracktion_engine/tracktion_engine.h>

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
    return (juce::String ("JUCE ") + juceVersion + ", Tracktion Engine " + version::tracktionEngine).toStdString();
}
} // namespace vibe
