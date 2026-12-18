# C++ unit tests (Catch2 v3). Each TEST_CASE is registered as its own CTest test.

include(Catch)

add_executable(vibe-tests unit/EngineInfoTests.cpp unit/EngineConstructionTests.cpp)
target_link_libraries(vibe-tests PRIVATE vibe::engine Catch2::Catch2WithMain
                                         juce::juce_recommended_warning_flags)
target_compile_definitions(vibe-tests PRIVATE VIBE_EXPECTED_VERSION="${PROJECT_VERSION}")
set_target_properties(vibe-tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")

# PRE_TEST discovery: test cases are listed when ctest runs, not at build time, so a build never
# fails because the test binary cannot start.
catch_discover_tests(vibe-tests DISCOVERY_MODE PRE_TEST)
