#pragma once

#include <juce_core/juce_core.h>

#include <functional>

namespace vibe
{
/** The folder for the engine's temporary files (unsaved-project staging, analysis outputs).

    juce::File::tempDirectory, except on macOS when the TMPDIR environment variable names an existing absolute
    folder: then that folder (T-103). macOS gives every process a per-user TMPDIR, and callers set it to isolate an
    engine (tests, T-018); JUCE's macOS temp directory instead is ~/Library/Caches/<executable name>, one folder
    shared by every instance of the executable, found through the user database (it ignores HOME and TMPDIR). */
[[nodiscard]] juce::File temporaryDirectory();

/** The user's application data folder (the engine's default settings folder is <this>/VibeDAW):
    juce::File::userApplicationDataDirectory, except
    - on macOS when the HOME environment variable names an existing absolute folder: <HOME>/Library;
    - on Windows when the APPDATA environment variable is an absolute path: that path.
    JUCE resolves these folders through NSHomeDirectory() and the Windows shell, which ignore the environment, so
    engines started with their own HOME / APPDATA (tests, T-018) would otherwise share one settings and recovery
    folder (T-103). On Linux JUCE already honours HOME and XDG_CONFIG_HOME. */
[[nodiscard]] juce::File userApplicationDataDirectory();

/** The number of this process, for the names of temporary files and their locks. */
[[nodiscard]] juce::int64 currentProcessId();

/** Deletes the file that juce::InterProcessLock creates for the lock `name` on POSIX (it never deletes it itself).
    Call only after releasing the lock. Windows uses a named mutex (no file). */
void deleteLockFile (const juce::String& name);

/** Runs `action` while holding the juce::InterProcessLock `name` of a process that is gone, then removes the lock.
    Returns false, without running it, if the lock is held or if that cannot be told. The latter needs its own code on
    POSIX: InterProcessLock::enter() also succeeds if the lock file cannot be opened or locked, so here the file must
    exist (its owner made it) and the system must grant the lock. Not for locks of this process: probing releases them.
 */
[[nodiscard]] bool runWithAbandonedLock (const juce::String& name, const std::function<void()>& action);
} // namespace vibe
