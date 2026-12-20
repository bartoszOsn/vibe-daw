#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <string>
#include <vector>

namespace vibe::plugins
{
/**
    Out-of-process plugin scanning (T-039, ADR-034 Q3).

    Examining a plugin file loads its code, and a broken plugin can crash or hang the process that loads it. So the
    engine never loads a plugin file to scan it: scanFileInChildProcess() starts a scanner child process (by default
    the engine's own executable in its scan-worker mode, see runScanWorker()) for one file, waits for it with a
    timeout and reads the plugin descriptions the child wrote to a temporary file. A child that crashes, hangs (it
    is killed) or exits without writing a complete result counts as a failed scan; the calling process is never
    affected.

    Every executable that may be used as the scanner must call runScanWorkerIfRequested() first thing in main()
    (vibe-engine) or JUCEApplication::initialise() (the desktop app).

    The child never outlives the engine for long, and never holds the engine's sockets (review of T-039, finding 1):
    - POSIX: the parent marks its descriptors close-on-exec before starting a child; a worker that initialises
      JUCE itself (vibe-engine) also closes every inherited descriptor >= 3 first thing. On Linux the worker asks
      for SIGKILL when the thread that started it dies (PR_SET_PDEATHSIG; scans run on the message thread).
    - Windows: the child is started without handle inheritance, inside a job object that kills it when the
      parent's job handle closes (also when the parent crashes or is killed).
    - Everywhere: a watchdog thread in the worker ends it (std::_Exit) when its time limit (the parent's timeout
      plus a margin, passed as the last argument) has passed, even if the parent is gone.
*/

/** First command-line argument of the scan-worker mode:
    `<exe> --plugin-scan-worker <format name> <plugin file> <output file> [<watchdog milliseconds>]`. */
inline constexpr const char* scanWorkerFlag = "--plugin-scan-worker";

/** Default time one plugin file may take to scan before its child process is killed. */
inline constexpr int defaultScanTimeoutMilliseconds = 15000;

/** Default time budget of one plugins.scan call. Well under the MCP server's 55 s request timeout, so a scan always
    answers in time; files not reached are reported as `remaining` and a later call continues with them. */
inline constexpr int defaultScanDeadlineMilliseconds = 40000;

/** The worker's watchdog ends it this long after the parent's timeout for the file (if the parent is gone and
    cannot kill it). Also the worker's limit when no watchdog argument is given. */
inline constexpr int scanWorkerWatchdogMarginMilliseconds = 5000;

/** How plugin files are scanned. */
struct ScannerOptions
{
    /** Executable started as the scanner child (it must support scanWorkerFlag). Default: this process's own
        executable. Tests that run in a different binary set the engine executable here. */
    juce::File workerExecutable = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    /** Per-file timeout; the child is killed after it. */
    int timeoutMilliseconds = defaultScanTimeoutMilliseconds;
    /** Time budget of one scan of many files (plugins::scan()); files not started in time are left for a later
        call. */
    int deadlineMilliseconds = defaultScanDeadlineMilliseconds;
};

/** Result of scanning one plugin file. */
struct FileScanResult
{
    /** The plugin types found in the file (empty if the scan failed). */
    std::vector<juce::PluginDescription> found;
    /** Why the scan failed; empty on success. A file that holds no plugin is a failure too. */
    std::string failure;
    /** The child did not finish within the timeout and was killed (failure says so too). */
    bool timedOut = false;

    [[nodiscard]] bool ok() const noexcept { return failure.empty(); }
};

/** Scans one plugin file (e.g. a .vst3 bundle) of format `formatName` ("VST3") in a child process. Blocks until
    the child finishes or the timeout expires. Never throws; never loads the plugin into this process. */
[[nodiscard]] FileScanResult scanFileInChildProcess (const juce::String& formatName, const juce::String& file,
                                                     const ScannerOptions& options = {});

/** If `arguments` (without the executable name) start with scanWorkerFlag, runs the scan worker and returns its
    exit code (0 = a complete result file was written, 2 = bad arguments, 1 = the result could not be written);
    otherwise returns -1 and does nothing. The worker starts its watchdog (scanWorkerWatchdogExitCode when it
    fires), initialises JUCE itself if no MessageManager exists (then it first closes inherited descriptors >= 3,
    so call it before opening anything), loads the plugin file in this process (it may crash or hang: that is why
    it runs in a child) and writes the descriptions of the plugin types it contains to the output file. */
/** Exit code of a scan worker ended by its watchdog. */
inline constexpr int scanWorkerWatchdogExitCode = 3;

[[nodiscard]] int runScanWorkerIfRequested (const juce::StringArray& arguments);
} // namespace vibe::plugins
