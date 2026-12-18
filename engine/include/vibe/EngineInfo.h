#pragma once

#include <string>

namespace vibe
{
/** Vibe DAW semantic version, e.g. "0.1.0". */
std::string versionString();

/** Versions of the bundled audio libraries, e.g. "JUCE 8.0.7, Tracktion Engine 3.2.0". */
std::string dependencyVersions();
} // namespace vibe
