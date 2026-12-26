# Read by ctest after the discovery of vibe-tests (tests/CMakeLists.txt).
# T-213: it keeps every processor busy; beside it, timing-sensitive tests would become flaky.
set_tests_properties("T-213 AC1 an analysis gets on beside programs that keep every processor busy" PROPERTIES RUN_SERIAL TRUE)
