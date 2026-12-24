#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace vibe::samples
{
/** Most folders the user can add. */
inline constexpr std::size_t maxSampleFolders = 100;
/** Most files indexed in all sample folders together (a file in two nested sample folders counts twice); the rest is
    reported as a problem of its folder. Bounds memory (about 0.5 KB per file) and the time of a search. */
inline constexpr std::size_t maxSampleFiles = 200'000;
/** Most problems kept per folder (SampleFolder::problems). */
inline constexpr std::size_t maxReportedProblems = 20;

struct ScanState;  // one folder with its scan (SampleLibrary.cpp)
struct ScanShared; // what the background threads share with the library (SampleLibrary.cpp)

/** Lower-case, composed form (NFC) of UTF-8 `text` for searching and sorting: Latin, Greek and Cyrillic letters, and
    composes kana and Hangul too. Does not depend on the C locale (towlower only maps ASCII in the "C" locale the
    engine runs in). */
[[nodiscard]] std::string foldCase (std::string_view text);

/**
    The user's sample folders (T-148, PRD 9.5): the list is an engine setting (Tracktion's property storage, like the
    plugin search paths), the index of their audio files is kept in memory and rebuilt at engine start.

    Threading: call everything on the message thread. No call touches the sample folders on disk, waits for a scan or
    does more than read an index that is ready. Every scan runs on a thread of its own, but only a few of them work at a
    time; one that makes no progress for a second gives its place to the next, so a hanging network drive delays the
    other folders only that long. A coordinator thread starts the scans, merges the finished (and partial) indexes into
    one that is sorted by name, swaps it in, and frees the old ones. While a folder is scanned again, queries use its
    previous index; a folder is `scanning` until its files are in the merged index. Removing a folder cancels its scan
    and hides its files at once.

    Scanning: subfolders are followed, including symbolic links and junctions, but every real folder is indexed once
    per sample folder (preferably under its real path) and links to a folder that contains the sample folder are
    skipped, so link loops end. Hidden names and the system's own folders (recycle bin, ...) are left out. The length
    and format of files whose size and modification time did not change are taken from the previous index.

    The destructor cancels the scans and waits up to `shutdownTimeout` in total. A thread that hangs in a file system
    call longer than that is left behind (it shares no state with the engine and ends when the call returns), so
    quitting never waits for a dead network drive.
*/
class SampleLibrary final
{
public:
    explicit SampleLibrary (tracktion::Engine& engineToUse);
    ~SampleLibrary();

    SampleLibrary (const SampleLibrary&) = delete;
    SampleLibrary& operator= (const SampleLibrary&) = delete;

    /** The folders with their scan state (samples.getFolders). */
    [[nodiscard]] schema::SampleFolders folders();

    [[nodiscard]] bool hasFolder (const juce::File& folder) const;
    /** True if `path` is a sample folder or, by its path, inside one. Links are not resolved, and `path` must not
       contain
        ".." segments (juce::File keeps some of them). */
    [[nodiscard]] bool contains (const juce::File& path) const;
    [[nodiscard]] std::size_t numFolders() const noexcept { return scans.size(); }

    /** Adds a folder (not in the list yet), stores the list and starts scanning. False: not stored, nothing changed. */
    [[nodiscard]] bool add (const juce::File& folder);
    /** Removes a folder of the list and stores the list. False: not stored, nothing changed. */
    [[nodiscard]] bool remove (const juce::File& folder);

    /** Scans one folder of the list, or all of them, again. */
    void rescan (const std::optional<juce::File>& folder = std::nullopt);

    struct Query
    {
        std::string text;                 ///< every word must occur in the file name
        std::optional<juce::File> folder; ///< only this folder (contains() must be true)
        bool recursive = true;            ///< with `folder`: its subfolders too
        std::size_t offset = 0;
        std::size_t limit = 50;
    };
    [[nodiscard]] schema::SamplesSearchResult search (const Query& query);

    /** The direct subfolders of `folder` (contains() must be true) that hold audio files. */
    [[nodiscard]] schema::SamplesListSubfoldersResult subfolders (const juce::File& folder);

    /** Tests only: called on the scan thread before a sample folder and before each audio file is read, for scans
        started afterwards; lets tests simulate a slow or hanging drive. */
    std::function<void (const std::filesystem::path&)> readHookForTests;
    /** Tests only: called before a thread is started; a std::system_error it throws stands for "no thread". */
    std::function<void()> threadStartHookForTests;
    /** Limits and rules for scans started afterwards; tests change them. */
    std::size_t maxFiles = maxSampleFiles;
    bool namesIgnoreCase = !juce::File::areFileNamesCaseSensitive();
    /** Longest time the destructor waits for scans; tests shorten it. */
    std::chrono::milliseconds shutdownTimeout{2000};

private:
    [[nodiscard]] bool store (const std::vector<juce::File>& folders);
    [[nodiscard]] std::vector<juce::File> folderList() const;

    tracktion::Engine& engine;
    const std::shared_ptr<ScanShared> shared;
    std::vector<std::shared_ptr<ScanState>> scans; ///< in the order of the list
    std::thread coordinator;                       ///< started with the first folder
};
} // namespace vibe::samples
