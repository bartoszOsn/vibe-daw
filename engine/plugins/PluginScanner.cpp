#include "vibe/plugins/PluginScanner.h"

#if JUCE_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#if JUCE_LINUX
#include <csignal>
#include <sys/prctl.h>
#endif

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace vibe::plugins
{
namespace
{
/** Root element of the worker's result file. The worker writes it (via a temporary file and a rename) only after
    the scan has finished, so a file with this root and complete="1" proves that the scan ran to the end. */
constexpr const char* resultTag = "VIBE_PLUGIN_SCAN";

/** Time to wait for a killed child to be reaped. */
constexpr int killWaitMilliseconds = 5000;

std::unique_ptr<juce::AudioPluginFormat> createFormat (const juce::String& formatName)
{
#if JUCE_PLUGINHOST_VST3
    if (formatName == juce::VST3PluginFormat::getFormatName())
        return std::make_unique<juce::VST3PluginFormat>();
#endif
    juce::ignoreUnused (formatName);
    return nullptr;
}

/** No crash dialog (Windows Error Reporting) for a crashing plugin: the child must just die, not wait for a click. */
void suppressCrashDialogs()
{
#if JUCE_WINDOWS
    ::SetErrorMode (SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
}

#if !JUCE_WINDOWS
/** The descriptors >= 3 open in this process (from /proc/self/fd or /dev/fd), without the one used to list them. */
std::vector<int> openDescriptors()
{
    std::vector<int> descriptors;
#if JUCE_LINUX
    const char* const listing = "/proc/self/fd";
#else
    const char* const listing = "/dev/fd";
#endif
    if (auto* directory = ::opendir (listing))
    {
        const int own = ::dirfd (directory);
        while (const auto* entry = ::readdir (directory))
        {
            char* end = nullptr;
            const long value = std::strtol (entry->d_name, &end, 10);
            if (end != entry->d_name && *end == '\0' && value >= 3 && value != own)
                descriptors.push_back (static_cast<int> (value));
        }
        ::closedir (directory);
    }
    return descriptors;
}

/** Parent side: no descriptor of this process (RPC server sockets, client connections, files) may leak into the
    scanner child. Descriptors created later (by other threads) are not covered; the vibe-engine worker closes those
    itself (closeInheritedDescriptors()). */
void markDescriptorsCloseOnExec()
{
    for (const int descriptor : openDescriptors())
        if (const int flags = ::fcntl (descriptor, F_GETFD); flags >= 0 && (flags & FD_CLOEXEC) == 0)
            ::fcntl (descriptor, F_SETFD, flags | FD_CLOEXEC);
}

/** Worker side (before anything else is opened): closes every inherited descriptor >= 3. */
void closeInheritedDescriptors()
{
    for (const int descriptor : openDescriptors())
        ::close (descriptor);
}
#endif

/** Worker side: the worker never outlives its time limit, and on Linux it dies with the thread that started it. */
void startWatchdog (int limitMilliseconds)
{
#if JUCE_LINUX
    // Signals the worker when the thread that started it ends (scans run on the long-lived message thread). If the
    // parent died before this call, the watchdog below still ends the worker.
    ::prctl (PR_SET_PDEATHSIG, SIGKILL);
#endif
    std::thread (
        [limitMilliseconds]
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (limitMilliseconds));
            std::_Exit (scanWorkerWatchdogExitCode);
        })
        .detach();
}

int runScanWorker (const juce::String& formatName, const juce::String& pluginFile, const juce::File& output,
                   int watchdogMilliseconds)
{
    suppressCrashDialogs();

    // vibe-engine calls this before JUCE is initialised; the desktop app calls it from initialise().
    std::optional<juce::ScopedJuceInitialiser_GUI> juceInit;
    if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
    {
#if !JUCE_WINDOWS
        // Nothing of this process is open yet, so every descriptor >= 3 was inherited (e.g. a socket that another
        // engine thread opened while the child was being started).
        closeInheritedDescriptors();
#endif
        juceInit.emplace();
    }
    startWatchdog (watchdogMilliseconds);

    auto format = createFormat (formatName);
    if (format == nullptr)
        return 2;

    juce::OwnedArray<juce::PluginDescription> found;
    format->findAllTypesForFile (found, pluginFile); // may crash or hang: the parent handles both

    juce::XmlElement result (resultTag);
    result.setAttribute ("file", pluginFile);
    for (const auto* description : found)
        result.addChildElement (description->createXml().release());
    result.setAttribute ("complete", 1);

    const juce::TemporaryFile temporary (output);
    if (!result.writeTo (temporary.getFile()) || !temporary.overwriteTargetFileWithTemporary())
        return 1;
    return 0;
}

/** How a scanner child ended. */
struct ChildOutcome
{
    bool started = false;
    bool finished = false; // false: timed out and killed
    std::uint32_t exitCode = 0;
};

#if JUCE_WINDOWS
/** Quotes one argument so that CommandLineToArgvW / the MSVC runtime read it back unchanged. */
std::wstring quoteArgument (const std::wstring& argument)
{
    if (!argument.empty() && argument.find_first_of (L" \t\n\v\"") == std::wstring::npos)
        return argument;
    std::wstring quoted = L"\"";
    for (auto it = argument.begin();; ++it)
    {
        std::size_t backslashes = 0;
        while (it != argument.end() && *it == L'\\')
        {
            ++it;
            ++backslashes;
        }
        if (it == argument.end())
        {
            quoted.append (backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"')
            quoted.append (backslashes * 2 + 1, L'\\');
        else
            quoted.append (backslashes, L'\\');
        quoted.push_back (*it);
    }
    quoted.push_back (L'"');
    return quoted;
}

/** Owns a Win32 handle. */
struct ScopedHandle
{
    HANDLE handle = nullptr;
    ScopedHandle() = default;
    explicit ScopedHandle (HANDLE h)
        : handle (h)
    {
    }
    ScopedHandle (const ScopedHandle&) = delete;
    ScopedHandle& operator= (const ScopedHandle&) = delete;
    ~ScopedHandle()
    {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
            ::CloseHandle (handle);
    }
};

/** Windows: CreateProcessW without handle inheritance (the child gets none of the engine's sockets), inside a job
    object with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: if this process dies, the system closes the job handle and
    kills the child. */
ChildOutcome runChild (const juce::StringArray& arguments, int timeoutMilliseconds)
{
    ChildOutcome outcome;

    std::wstring commandLine;
    for (const auto& argument : arguments)
    {
        if (!commandLine.empty())
            commandLine.push_back (L' ');
        commandLine += quoteArgument (argument.toWideCharPointer());
    }

    const ScopedHandle job (::CreateJobObjectW (nullptr, nullptr));
    if (job.handle != nullptr)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject (job.handle, JobObjectExtendedLimitInformation, &limits, sizeof (limits));
    }

    const std::wstring executable = arguments[0].toWideCharPointer();
    STARTUPINFOW startup{};
    startup.cb = sizeof (startup);
    PROCESS_INFORMATION info{};
    if (!::CreateProcessW (executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                           CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info))
        return outcome;
    const ScopedHandle process (info.hProcess);
    {
        const ScopedHandle thread (info.hThread);
        if (job.handle != nullptr)
            ::AssignProcessToJobObject (job.handle, info.hProcess); // if it fails, the watchdog still ends the child
        ::ResumeThread (info.hThread);
    }
    outcome.started = true;

    if (::WaitForSingleObject (info.hProcess, static_cast<DWORD> (timeoutMilliseconds)) != WAIT_OBJECT_0)
    {
        ::TerminateProcess (info.hProcess, 1);
        ::WaitForSingleObject (info.hProcess, static_cast<DWORD> (killWaitMilliseconds));
        return outcome;
    }
    DWORD exitCode = 0;
    ::GetExitCodeProcess (info.hProcess, &exitCode);
    outcome.finished = true;
    outcome.exitCode = exitCode;
    return outcome;
}
#else
/** POSIX: juce::ChildProcess (fork + exec), after marking this process's descriptors close-on-exec. */
ChildOutcome runChild (const juce::StringArray& arguments, int timeoutMilliseconds)
{
    ChildOutcome outcome;
    markDescriptorsCloseOnExec();
    juce::ChildProcess child;
    // No stdout/stderr pipes: nobody would read them, and a chatty plugin could fill a pipe and block.
    if (!child.start (arguments, 0))
        return outcome;
    outcome.started = true;
    if (!child.waitForProcessToFinish (timeoutMilliseconds))
    {
        child.kill();
        [[maybe_unused]] const bool reaped = child.waitForProcessToFinish (killWaitMilliseconds);
        return outcome;
    }
    outcome.finished = true;
    outcome.exitCode = child.getExitCode();
    return outcome;
}
#endif

std::string describeExit (std::uint32_t exitCode)
{
#if JUCE_WINDOWS
    return " (exit code 0x" + juce::String::toHexString (static_cast<juce::int64> (exitCode)).toStdString() + ")";
#else
    // juce::ChildProcess reports 0 for a child killed by a signal; anything else is a real exit status.
    return exitCode == 0 ? std::string() : " (exit code " + std::to_string (exitCode) + ")";
#endif
}
} // namespace

int runScanWorkerIfRequested (const juce::StringArray& arguments)
{
    if (arguments.isEmpty() || arguments[0] != scanWorkerFlag)
        return -1;
    if ((arguments.size() != 4 && arguments.size() != 5) || !juce::File::isAbsolutePath (arguments[3]))
        return 2;
    int watchdogMilliseconds = defaultScanTimeoutMilliseconds + scanWorkerWatchdogMarginMilliseconds;
    if (arguments.size() == 5)
    {
        if (!arguments[4].containsOnly ("0123456789") || arguments[4].isEmpty() || arguments[4].length() > 9)
            return 2;
        watchdogMilliseconds = arguments[4].getIntValue();
    }
    return runScanWorker (arguments[1], arguments[2], juce::File (arguments[3]), watchdogMilliseconds);
}

FileScanResult scanFileInChildProcess (const juce::String& formatName, const juce::String& file,
                                       const ScannerOptions& options)
{
    FileScanResult result;
    try
    {
        if (!options.workerExecutable.existsAsFile())
        {
            result.failure =
                "the scanner executable was not found: " + options.workerExecutable.getFullPathName().toStdString();
            return result;
        }

        const auto output = juce::File::createTempFile (".vibe-plugin-scan.xml");
        const struct RemoveOnExit
        {
            juce::File file;
            ~RemoveOnExit() { file.deleteFile(); }
        } removeOutput{output};

        const auto child = runChild (
            juce::StringArray{options.workerExecutable.getFullPathName(), scanWorkerFlag, formatName, file,
                              output.getFullPathName(),
                              juce::String (options.timeoutMilliseconds + scanWorkerWatchdogMarginMilliseconds)},
            options.timeoutMilliseconds);
        if (!child.started)
        {
            result.failure = "the scanner process could not be started";
            return result;
        }
        if (!child.finished)
        {
            result.timedOut = true;
            result.failure = "timed out after " + std::to_string ((options.timeoutMilliseconds + 999) / 1000) +
                             " s (the scanner process was killed)";
            return result;
        }
        const auto exitCode = child.exitCode;

        const auto xml = output.existsAsFile() ? juce::parseXML (output) : nullptr;
        if (xml == nullptr || !xml->hasTagName (resultTag) || xml->getIntAttribute ("complete") != 1)
        {
            result.failure = "the plugin crashed the scanner process" + describeExit (exitCode);
            return result;
        }

        for (const auto* element : xml->getChildIterator())
        {
            juce::PluginDescription description;
            if (description.loadFromXml (*element))
                result.found.push_back (description);
        }
        if (result.found.empty())
            result.failure = "no plugin found in the file";
    }
    catch (const std::exception& error)
    {
        result.found.clear();
        result.failure = std::string ("scan failed: ") + error.what();
    }
    return result;
}
} // namespace vibe::plugins
