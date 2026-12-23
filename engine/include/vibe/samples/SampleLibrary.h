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
#include <vector>

namespace vibe::samples
{
/** Most folders the user can add (each has its own scan thread while it is scanned). */
inline constexpr std::size_t maxSampleFolders = 100;
/** Most files indexed per folder; the rest is reported as a problem. Bounds memory and the time of a search. */
inline constexpr std::size_t maxFilesPerFolder = 200'000;
/** Most problems kept per folder (SampleFolder::problems). */
inline constexpr std::size_t maxReportedProblems = 20;

struct FolderIndex; // immutable result of a scan (SampleLibrary.cpp)
class FolderScan;   // one folder with its background scan (SampleLibrary.cpp)

/** Lower-case form of UTF-8 `text` for searching and sorting. Does not depend on the C locale (towlower only maps
    ASCII in the "C" locale the engine runs in): covers Latin, Greek and Cyrillic letters. */
[[nodiscard]] std::string foldCase (std::string_view text);

/**
    The user's sample folders (T-148, PRD 9.5): the list is an engine setting (Tracktion's property storage, like the
    plugin search paths), the index of their audio files is kept in memory and rebuilt at engine start.

    Threading: call everything on the message thread. No call touches the sample folders on disk, waits for a scan or
    runs longer than the in-memory index needs: each folder is scanned by a thread of its own, so a slow or hanging
    network drive delays neither the message thread nor the other folders. A scan publishes immutable indexes; while a
    folder is scanned again, queries use its previous index. Removing a folder cancels its scan.

    Scanning: subfolders are followed, including symbolic links and junctions, but every real folder is indexed once
    per sample folder (preferably under its real path) and links to a folder that contains the sample folder are
    skipped, so link loops end. The length and format of files whose size and modification time did not change are
    taken from the previous index.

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
    /** Longest time the destructor waits for scans; tests shorten it. */
    std::chrono::milliseconds shutdownTimeout{2000};

private:
    struct MergedIndex;

    [[nodiscard]] bool store (const std::vector<juce::File>& folders);
    [[nodiscard]] std::vector<juce::File> folderList() const;
    /** All files of all folders by name, each path once; rebuilt only after an index changed. */
    const MergedIndex& merged();
    /** Drops cancelled scans that have ended. */
    void releaseEndedScans();

    tracktion::Engine& engine;
    std::vector<std::unique_ptr<FolderScan>> scans;
    std::vector<std::unique_ptr<FolderScan>> cancelledScans; ///< of removed folders, until their thread has ended
    std::unique_ptr<MergedIndex> mergedIndex;
};
} // namespace vibe::samples
