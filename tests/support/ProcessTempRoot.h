#pragma once

// Per-process temporary root for test binaries (T-018, ADR-019).
//
// Several test processes run at the same time under `ctest -j`. Each one gets its own folder
// `<system temp>/vibe-tests-<pid>-<random>/`, created atomically on first use and deleted when the test run
// ends. TempDir, TestEngine settings, Tracktion temp files and JUCE's temp directory all live below it, so two
// processes never share a file.

#include <juce_core/juce_core.h>

namespace vibe::test
{
/** The system temp directory as the C++ library sees it (TMPDIR on POSIX, GetTempPath on Windows), read once
    before this process redirects TMPDIR/TMP/TEMP to its own root. */
[[nodiscard]] const juce::File& systemTempDirectory();

/** This process's private temp root (created on first call; removed at the end of the test run). */
[[nodiscard]] const juce::File& processTempRoot();
} // namespace vibe::test
