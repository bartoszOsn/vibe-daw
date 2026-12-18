#include "vibe/EngineInfo.h"
#include "vibe/Version.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

TEST_CASE ("T-002 AC1 engine version matches PROJECT_VERSION", "[engine][version]")
{
    REQUIRE (vibe::versionString() == std::string (VIBE_EXPECTED_VERSION));
    REQUIRE (vibe::versionString() == std::to_string (vibe::version::major) + "." +
                                          std::to_string (vibe::version::minor) + "." +
                                          std::to_string (vibe::version::patch));
}

TEST_CASE ("T-002 AC1 dependency versions name JUCE and Tracktion Engine", "[engine][version]")
{
    const auto deps = vibe::dependencyVersions();
    CHECK (deps.find ("JUCE 8.") != std::string::npos);
    CHECK (deps.find (std::string ("Tracktion Engine ") + vibe::version::tracktionEngine) != std::string::npos);
}
