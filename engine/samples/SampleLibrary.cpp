#include "vibe/samples/SampleLibrary.h"

#if JUCE_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "vibe/SettingsFile.h"
#include "vibe/model/AudioFiles.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>

namespace vibe::samples
{
namespace fs = std::filesystem;

namespace
{
/** Settings key of the sample folders (an XML list of <FOLDER path="..."/>). */
constexpr const char* sampleFoldersKey = "vibeSampleFolders";

/** While a folder is scanned for the first time, the files found so far are published at most this often. */
constexpr std::chrono::milliseconds partialIndexInterval{1000};

/** Most scans that read the disk at the same time: more would only compete for it and for the CPU. */
constexpr std::size_t maxActiveScans = 2;

/** A scan that made no progress for this long (e.g. a drive that hangs or starts up) gives its place to another. */
constexpr std::chrono::milliseconds stallLimit{1000};

/** How often the coordinator looks again while something is waiting for time to pass (a stalled scan, a merge). */
constexpr std::chrono::milliseconds coordinatorPollInterval{50};

constexpr const char* noThreadReason = "the scan could not be started (no thread available); scan again later";

const char separator = static_cast<char> (fs::path::preferred_separator);

std::string toStd (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

juce::String fromUtf8 (std::string_view text)
{
    return juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
}

fs::path toPath (const juce::File& file)
{
#if JUCE_WINDOWS
    return fs::path (file.getFullPathName().toWideCharPointer());
#else
    return fs::path (file.getFullPathName().toStdString());
#endif
}

/** `text` if it is valid UTF-8, otherwise with U+FFFD for the invalid bytes (`valid` false): POSIX file names are
    arbitrary bytes, but paths travel as JSON. */
std::string validUtf8 (std::string text, bool& valid)
{
    valid = true;
    if (std::all_of (text.begin(), text.end(), [] (char c) { return static_cast<unsigned char> (c) < 0x80; }))
        return text;
    try
    {
        (void)nlohmann::json (text).dump(); // throws for invalid UTF-8
        return text;
    }
    catch (const nlohmann::json::exception&)
    {
        valid = false;
        const auto replaced = nlohmann::json (text).dump (-1, ' ', false, nlohmann::json::error_handler_t::replace);
        return nlohmann::json::parse (replaced).get<std::string>();
    }
}

std::string fileNameOf (const fs::path& path, bool& valid)
{
#if JUCE_WINDOWS
    try
    {
        const auto name = path.filename().u8string(); // throws for unpaired surrogates
        valid = true;
        return std::string (name.begin(), name.end());
    }
    catch (const std::exception&)
    {
        valid = false;
        return "?";
    }
#else
    return validUtf8 (path.filename().string(), valid);
#endif
}

std::string join (const std::string& folder, const std::string& name)
{
    return !folder.empty() && folder.back() == separator ? folder + name : folder + separator + name;
}

/** True if `path` is inside `folder` (by the text of the paths). */
bool isInside (std::string_view path, std::string_view folder)
{
    return path.size() > folder.size() && path.substr (0, folder.size()) == folder &&
           (folder.back() == separator || path[folder.size()] == separator);
}

/** The parent of a folder inside `root`. */
std::string parentFolder (const std::string& folder, const std::string& root)
{
    auto parent = folder.substr (0, folder.rfind (separator));
    return parent.size() < root.size() ? root : parent; // root "D:\"
}

/** Not std::error_code::message(): that is in the system's code page on Windows, not UTF-8. */
std::string describe (const std::error_code& error)
{
    if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted)
        return "permission denied";
    if (error == std::errc::no_such_file_or_directory)
        return "it no longer exists";
    return "cannot be read (system error " + std::to_string (error.value()) + ")";
}

std::string extensionOf (std::string_view name)
{
    const auto dot = name.rfind ('.');
    return dot == std::string_view::npos ? std::string() : foldCase (name.substr (dot + 1));
}

bool isAudioFileName (std::string_view name)
{
    static constexpr std::array<std::string_view, 7> extensions{"wav", "wave", "aif", "aiff", "aifc", "flac", "mp3"};
    return std::find (extensions.begin(), extensions.end(), extensionOf (name)) != extensions.end();
}

/** Folders in which the system keeps deleted files and its own data; whole drives may be added. */
bool isSystemFolderName (std::string_view name)
{
    static constexpr std::array<std::string_view, 4> names{"$recycle.bin", "recycler", "system volume information",
                                                           "lost+found"};
    return std::find (names.begin(), names.end(), foldCase (name)) != names.end();
}

/** True for a file whose content is only in the cloud (OneDrive, Dropbox, ...): reading it would download it.
    Windows only; other systems have no common mark for such files. */
bool isOnlineOnly ([[maybe_unused]] const fs::path& file)
{
#if JUCE_WINDOWS
    constexpr DWORD recallOnOpen = 0x00040000;       // FILE_ATTRIBUTE_RECALL_ON_OPEN
    constexpr DWORD recallOnDataAccess = 0x00400000; // FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
    const auto attributes = GetFileAttributesW (file.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & (FILE_ATTRIBUTE_OFFLINE | recallOnOpen | recallOnDataAccess)) != 0;
#else
    return false;
#endif
}

struct AudioProperties
{
    schema::SampleFormat format = schema::SampleFormat::wav;
    double lengthSeconds = 0.0;
    double sampleRate = 0.0;
    int channels = 0;
};

double toSeconds (std::int64_t samples, double sampleRate)
{
    return std::round (static_cast<double> (samples) / sampleRate * 1.0e6) / 1.0e6;
}

/** Length and format of an audio file, or what is wrong with it. */
std::variant<AudioProperties, std::string> readAudioProperties (const juce::File& file, bool mp3)
{
    if (!mp3)
    {
        const auto probed = model::probeAudioFile (file); // what clip.importAudio accepts
        if (const auto* failure = std::get_if<model::AudioFileFailure> (&probed))
            return failure->message;
        const auto& info = std::get<model::AudioFileInfo> (probed);
        const auto format = info.format == model::AudioFileFormat::aiff   ? schema::SampleFormat::aiff
                            : info.format == model::AudioFileFormat::flac ? schema::SampleFormat::flac
                                                                          : schema::SampleFormat::wav;
        return AudioProperties{format, toSeconds (info.lengthInSamples, info.sampleRate), info.sampleRate,
                               info.numChannels};
    }

    auto stream = std::make_unique<juce::FileInputStream> (file);
    if (!stream->openedOk())
        return "Cannot read the audio file: " + stream->getStatus().getErrorMessage().toStdString();
    // Buffered: JUCE's decoder looks for the first frame byte by byte.
    juce::MP3AudioFormat format;
    const std::unique_ptr<juce::AudioFormatReader> reader (
        format.createReaderFor (new juce::BufferedInputStream (stream.release(), 32768, true), true));
    if (reader == nullptr || !(reader->sampleRate > 0.0) || reader->numChannels == 0 || reader->lengthInSamples <= 0)
        return std::string ("Not a readable MP3 file");
    return AudioProperties{schema::SampleFormat::mp3, toSeconds (reader->lengthInSamples, reader->sampleRate),
                           reader->sampleRate, static_cast<int> (reader->numChannels)};
}

/** One indexed file. */
struct Entry
{
    schema::SampleFile file;
    std::string foldedName;
    std::string foldedPath;         ///< only where file names ignore case (otherwise the path itself tells files apart)
    std::uint32_t folderNumber = 0; ///< FolderIndex::Folder::number of file.folder
    std::uintmax_t size = 0;
    fs::file_time_type modified;
};

/** Equal for the same file in two nested sample folders, also if these are spelled differently. */
const std::string& identity (const Entry& entry)
{
    return entry.foldedPath.empty() ? entry.file.path : entry.foldedPath;
}

/** By name, then by identity. */
int compare (const Entry& a, const Entry& b)
{
    const auto order = a.foldedName.compare (b.foldedName);
    return order != 0 ? order : identity (a).compare (identity (b));
}

std::string displayName (const juce::File& folder)
{
    const auto name = folder.getFileName(); // empty for a drive ("D:\")
    return (name.isEmpty() ? folder.getFullPathName() : name).toStdString();
}
} // namespace

//==============================================================================
struct FolderIndex
{
    struct Folder
    {
        std::uint32_t number = 0;            ///< 0, 1, ... within the index
        std::int64_t files = 0;              ///< directly in the folder
        std::int64_t totalFiles = 0;         ///< with all subfolders
        std::vector<std::string> subfolders; ///< paths of the direct subfolders, by name
    };

    schema::SampleFolderState state = schema::SampleFolderState::pending;
    std::vector<Entry> files;              ///< in the order of compare(), then by path
    std::map<std::string, Folder> folders; ///< by path: the sample folder and every subfolder that holds files
    /** The paths in `folders` by their foldCase() form; only where file names ignore case. */
    std::unordered_map<std::string, std::string> foldedFolders;
    std::vector<schema::SampleProblem> problems;
    std::int64_t problemCount = 0;

    /** Sorts the files and builds the folder tree. */
    void finish (const std::string& root, bool namesIgnoreCase)
    {
        std::sort (files.begin(), files.end(),
                   [] (const Entry& a, const Entry& b)
                   {
                       const auto order = compare (a, b);
                       return order != 0 ? order < 0 : a.file.path < b.file.path;
                   });
        const auto node = [this] (const std::string& path) -> Folder&
        {
            const auto [position, added] = folders.try_emplace (path);
            if (added)
                position->second.number = static_cast<std::uint32_t> (folders.size() - 1);
            return position->second;
        };
        for (auto& entry : files)
        {
            auto& own = node (entry.file.folder);
            ++own.files;
            entry.folderNumber = own.number;
            for (auto folder = entry.file.folder;; folder = parentFolder (folder, root))
            {
                ++node (folder).totalFiles;
                if (folder == root)
                    break;
            }
        }
        for (const auto& [path, folder] : folders)
            if (path != root)
                folders[parentFolder (path, root)].subfolders.push_back (path); // an existing entry
        for (auto& [path, folder] : folders)
        {
            std::vector<std::pair<std::string, std::string>> byFoldedName;
            for (auto& subfolder : folder.subfolders)
                byFoldedName.emplace_back (foldCase (subfolder), std::move (subfolder));
            std::sort (byFoldedName.begin(), byFoldedName.end());
            folder.subfolders.clear();
            for (auto& [folded, subfolder] : byFoldedName)
                folder.subfolders.push_back (std::move (subfolder));
        }
        if (namesIgnoreCase)
            for (const auto& [path, folder] : folders)
                foldedFolders.emplace (foldCase (path), path);
    }

    /** The path of `folder` as this index spells it, or null if it holds no audio files (yet). */
    [[nodiscard]] const std::string* find (const std::string& folder) const
    {
        if (const auto exact = folders.find (folder); exact != folders.end())
            return &exact->first;
        if (foldedFolders.empty())
            return nullptr;
        const auto folded = foldedFolders.find (foldCase (folder));
        return folded != foldedFolders.end() ? &folded->second : nullptr;
    }
};

namespace
{
using ReadHook = std::function<void (const fs::path&)>;
using Clock = std::chrono::steady_clock;

/** Whether a scan may work (at most maxActiveScans at a time). */
enum class Slot
{
    none,   ///< not running
    held,   ///< may work
    lost,   ///< stalled, so another scan may work; still running
    wanted, ///< makes progress again after a stall and waits for its turn
};
} // namespace

/** One sample folder. Everything that is not const or atomic is guarded by ScanShared::mutex, except `thread`. */
struct ScanState
{
    explicit ScanState (const juce::File& folderToScan)
        : folder (folderToScan)
        , root (toPath (folderToScan))
        , rootText (toStd (folderToScan))
    {
    }

    const juce::File folder;
    const fs::path root;
    const std::string rootText;
    std::atomic<bool> cancelled{false}; ///< for ever: the folder was removed or the library is being destroyed

    bool requested = false; ///< to be scanned (once more)
    bool running = false;   ///< the scan thread is working on this folder
    // The scan thread writes `lastProgress` and reads `slot` for every item it finds, without the lock: the message
    // thread would wait for that lock while the scan thread has it but no core (T-215). `slot` changes with the lock.
    std::atomic<Slot> slot{Slot::none};
    std::atomic<Clock::time_point> lastProgress{Clock::time_point{}};
    std::size_t reservedFiles = 0; ///< part of ScanShared::reservedFiles
    ReadHook readHook;
    std::shared_ptr<const FolderIndex> index = std::make_shared<FolderIndex>();
    bool merged = true; ///< the merged index holds `index` (or there is nothing to merge yet)
    std::thread thread; ///< used by the coordinator, and by ~SampleLibrary after the coordinator has ended

    [[nodiscard]] bool isScanning() const { return requested || running || !merged; }
};

/** All files of all sample folders by name. Immutable. What a search reads for many files is stored in compact arrays
    here: following a pointer to 200,000 entries would take most of its time. */
struct MergedIndex
{
    struct Source
    {
        std::shared_ptr<const ScanState> scan;
        std::shared_ptr<const FolderIndex> index; ///< keeps the entries alive
        std::uint32_t firstFolder = 0;            ///< its FolderIndex::Folder::number 0 in `folders`
    };
    struct Item
    {
        const Entry* entry = nullptr;
        std::uint32_t source = 0;      ///< index into `sources`
        bool sameFileAsBefore = false; ///< same identity() as the item before (nested sample folders)
    };

    std::vector<Source> sources;
    std::vector<Item> files;            ///< in the order of compare(), then by source
    bool listsFilesTwice = false;       ///< any Item::sameFileAsBefore
    std::uint32_t numFolders = 0;       ///< of all sources
    std::vector<std::uint32_t> folders; ///< per file: Source::firstFolder + Entry::folderNumber
    std::string names;                  ///< Entry::foldedName + '\n' of all files (a search word never contains '\n')
    std::vector<std::uint32_t> nameBegins; ///< per file: where its name begins in `names`; and the end of the last one
    /** Per file: how many bytes at the beginning of its name are equal in the file before (0 for the first file). */
    std::vector<std::uint16_t> sharedWithBefore;
    std::array<std::uint32_t, 256> byteCounts{}; ///< how often each byte occurs in `names`
};

/** What the message thread, the coordinator and the scan threads share. Holds no reference to the engine, so a scan
    thread that hangs in a file system call may outlive everything else. */
struct ScanShared
{
    /** Held only for short, bounded work, because the message thread takes it. Whoever may wake a thread takes it with
        ScanLock. */
    std::mutex mutex;
    std::condition_variable coordinatorWakeUp;
    std::condition_variable scansChanged; ///< a scan ended, got a slot or was cancelled
    bool wakeUp = false;
    bool notifyCoordinator = false; ///< by ScanLock, when it unlocks
    bool notifyScans = false;       ///< the same
    bool stopping = false;
    bool mergeWanted = false;
    bool namesIgnoreCase = false;
    std::size_t maxFiles = 0;
    std::size_t reservedFiles = 0;                 ///< files of all sample folders; at most maxFiles
    std::vector<std::shared_ptr<ScanState>> scans; ///< also cancelled ones until their thread has ended
    std::shared_ptr<const MergedIndex> merged = std::make_shared<MergedIndex>(); ///< never null

    // Call these with the mutex locked by a ScanLock.

    void wakeCoordinator()
    {
        wakeUp = true;
        notifyCoordinator = true;
    }

    void wakeScans() { notifyScans = true; }

    void releaseFiles (ScanState& scan, std::size_t keep)
    {
        if (scan.reservedFiles <= keep)
            return;
        reservedFiles -= scan.reservedFiles - keep;
        scan.reservedFiles = keep;
    }

    /** Replaces the index of `scan`; the caller frees the returned previous one without the lock. */
    [[nodiscard]] std::shared_ptr<const FolderIndex> publish (ScanState& scan, std::shared_ptr<const FolderIndex> index)
    {
        if (index->state != schema::SampleFolderState::pending) // the scan is complete
            releaseFiles (scan, index->files.size());
        scan.index.swap (index);
        scan.merged = false;
        mergeWanted = true;
        wakeCoordinator();
        return index;
    }

    void cancel (ScanState& scan)
    {
        scan.cancelled = true;
        releaseFiles (scan, 0);
        mergeWanted = true; // without its files
        wakeScans();
        wakeCoordinator();
    }
};

/** Locks ScanShared::mutex and wakes other threads only after it has unlocked it. On a busy machine the woken thread
    often takes over the core at once; if this one still had the lock then, the message thread would wait for it until
    it gets a core again (T-215: up to 27 ms). */
class ScanLock final
{
public:
    explicit ScanLock (ScanShared& sharedToLock)
        : shared (sharedToLock)
        , mutexLock (sharedToLock.mutex)
    {
    }
    ~ScanLock()
    {
        if (mutexLock.owns_lock())
            unlock();
    }
    ScanLock (const ScanLock&) = delete;
    ScanLock& operator= (const ScanLock&) = delete;

    void lock() { mutexLock.lock(); }

    void unlock()
    {
        const auto coordinator = std::exchange (shared.notifyCoordinator, false);
        const auto scans = std::exchange (shared.notifyScans, false);
        mutexLock.unlock();
        if (coordinator)
            shared.coordinatorWakeUp.notify_one();
        if (scans)
            shared.scansChanged.notify_all();
    }

    template <typename Predicate>
    void wait (std::condition_variable& condition, Predicate ready)
    {
        wakeOthers();
        condition.wait (mutexLock, ready);
    }

    template <typename Predicate>
    void waitFor (std::condition_variable& condition, std::chrono::milliseconds limit, Predicate ready)
    {
        wakeOthers();
        condition.wait_for (mutexLock, limit, ready);
    }

private:
    void wakeOthers()
    {
        if (!shared.notifyCoordinator && !shared.notifyScans)
            return;
        unlock();
        lock();
    }

    ScanShared& shared;
    std::unique_lock<std::mutex> mutexLock;
};

namespace
{
std::shared_ptr<const FolderIndex> failedIndex (const std::string& folder, const std::string& reason)
{
    auto index = std::make_shared<FolderIndex>();
    index->state = schema::SampleFolderState::unreadable;
    index->problemCount = 1;
    index->problems.push_back ({folder, reason});
    return index;
}

/** One scan of a sample folder, on the scan thread. */
class Scanner
{
public:
    Scanner (ScanShared& sharedToUse, ScanState& stateToUse, std::shared_ptr<const FolderIndex> previousIndex,
             ReadHook hook, bool ignoreCase)
        : shared (sharedToUse)
        , namesIgnoreCase (ignoreCase)
        , state (stateToUse)
        , previous (std::move (previousIndex))
        , readHook (std::move (hook))
    {
        for (const auto& entry : previous->files)
            known.emplace (entry.file.path, &entry);
    }

    void run()
    {
        if (readHook)
            readHook (state.root);
        progress();

        std::error_code error;
        const auto status = fs::status (state.root, error);
        if (status.type() == fs::file_type::not_found)
            return finish (schema::SampleFolderState::missing);
        if (!fs::exists (status) || !fs::is_directory (status))
        {
            addProblem (state.rootText, fs::exists (status) ? "not a folder" : describe (error));
            return finish (schema::SampleFolderState::unreadable);
        }
        if (fs::directory_iterator probe (state.root, error); error)
        {
            addProblem (state.rootText, describe (error));
            return finish (schema::SampleFolderState::unreadable);
        }

        canonicalRoot = fs::canonical (state.root, error);
        if (error)
            canonicalRoot = state.root; // some virtual drives on Windows have no final path

        folders.push_back ({state.root, state.rootText});
        while (!stopped() && !(folders.empty() && links.empty()))
        {
            if (!folders.empty())
            {
                const auto folder = std::move (folders.back());
                folders.pop_back();
                scanFolder (folder, false);
            }
            else
            {
                // Links last: a folder that is also reachable without a link is indexed under its real path.
                const auto link = std::move (links.extract (links.begin()).value());
                scanFolder ({link.second, link.first}, true);
            }
        }
        if (!state.cancelled)
            finish (schema::SampleFolderState::ready);
    }

private:
    struct FolderPath
    {
        fs::path path;
        std::string text; ///< UTF-8, as reported to clients
    };

    [[nodiscard]] bool stopped() const { return state.cancelled || full; }

    /** Call this between accesses to the disk. After a stall it waits until the scan may work again. */
    void progress()
    {
        state.lastProgress = Clock::now();
        if (state.slot != Slot::lost) // if it is lost right after this, the next call notices
            return;
        ScanLock lock (shared);
        state.slot = Slot::wanted;
        shared.wakeCoordinator();
        lock.wait (shared.scansChanged, [this] { return state.cancelled || state.slot == Slot::held; });
    }

    /** False if all sample folders together hold the largest number of files. The files of the previous index stay
        reserved for this folder during a scan. */
    [[nodiscard]] bool reserveFile()
    {
        const std::scoped_lock lock (shared.mutex);
        if (result.files.size() < state.reservedFiles)
            return true;
        fileLimit = shared.maxFiles;
        if (state.cancelled || shared.reservedFiles >= fileLimit)
            return false;
        ++shared.reservedFiles;
        ++state.reservedFiles;
        return true;
    }

    void publish (FolderIndex&& index)
    {
        index.finish (state.rootText, namesIgnoreCase);
        auto shareable = std::make_shared<const FolderIndex> (std::move (index));
        ScanLock lock (shared);
        const auto previousIndex = shared.publish (state, std::move (shareable));
        lock.unlock(); // before the previous index is freed
    }

    void addProblem (const std::string& path, std::string reason)
    {
        ++result.problemCount;
        if (result.problems.size() < maxReportedProblems)
            result.problems.push_back ({path, std::move (reason)});
    }

    void finish (schema::SampleFolderState newState)
    {
        result.state = newState;
        publish (std::move (result));
    }

    /** During the first scan: lets clients see the files found so far. Copying and sorting them takes at most about
        5 % of the scan's time. */
    void publishPartially()
    {
        const auto now = Clock::now();
        if (previous->state != schema::SampleFolderState::pending || now < nextPartialIndex)
            return;
        publish (FolderIndex (result));
        const auto end = Clock::now();
        nextPartialIndex = end + std::max<Clock::duration> (partialIndexInterval, 20 * (end - now));
    }

    /** True if this real folder was not scanned yet and, for a link, does not lead back to a parent of the root. */
    bool enter (const FolderPath& folder, bool isLink)
    {
        std::error_code error;
        auto real = fs::canonical (folder.path, error);
        if (error)
        {
            if (isLink)
            {
                addProblem (folder.text, describe (error));
                return false;
            }
            real = folder.path;
        }
        if (isLink)
        {
            const auto end = std::mismatch (real.begin(), real.end(), canonicalRoot.begin(), canonicalRoot.end());
            if (end.first == real.end())
                return false; // the sample folder itself or a parent of it
        }
        return visited.insert (std::move (real)).second;
    }

    void scanFolder (const FolderPath& folder, bool isLink)
    {
        if (!enter (folder, isLink))
            return;

        std::error_code error;
        fs::directory_iterator item (folder.path, error);
        if (error)
            return addProblem (folder.text, describe (error));

        for (; item != fs::directory_iterator(); item.increment (error))
        {
            if (stopped())
                return;
            progress();
            scanItem (folder, *item);
        }
        if (error)
            addProblem (folder.text, describe (error)); // e.g. the drive was disconnected
    }

    void scanItem (const FolderPath& folder, const fs::directory_entry& item)
    {
        bool validName = true;
        const auto name = fileNameOf (item.path(), validName);
        if (name.empty() || name.front() == '.')
            return; // hidden, e.g. macOS "._Kick.wav" resource files

        auto text = join (folder.text, name);
        std::error_code error;
        if (item.is_directory (error))
        {
            if (isSystemFolderName (name))
                return;
            if (!validName)
                return addProblem (text, "the name is not valid Unicode");
            // Symbolic links and Windows junctions have another type when they are not followed.
            std::error_code linkError;
            if (item.symlink_status (linkError).type() == fs::file_type::directory)
                folders.push_back ({item.path(), std::move (text)});
            else
                links.emplace (std::move (text), item.path());
            return;
        }
        if (!isAudioFileName (name))
            return;
        if (!item.is_regular_file (error)) // follows links; false for e.g. pipes, which must not be opened
        {
            if (error && error != std::errc::no_such_file_or_directory)
                addProblem (text, describe (error));
            return;
        }
        if (!validName)
            return addProblem (text, "the name is not valid Unicode");
        if (!reserveFile())
        {
            full = true;
            return addProblem (state.rootText,
                               "only " + std::to_string (result.files.size()) +
                                   " files of this folder are listed: all sample folders together can hold " +
                                   std::to_string (fileLimit) +
                                   " files (files in nested sample folders count twice). Remove a sample folder, or "
                                   "replace this one by some of its subfolders, and scan again");
        }
        scanFile (folder, item, name, std::move (text));
    }

    void scanFile (const FolderPath& folder, const fs::directory_entry& item, const std::string& name, std::string text)
    {
        if (readHook)
            readHook (item.path());

        std::error_code sizeError;
        std::error_code timeError;
        const auto size = item.file_size (sizeError);
        const auto modified = item.last_write_time (timeError);

        if (const auto it = known.find (text); it != known.end() && !sizeError && !timeError &&
                                               it->second->size == size && it->second->modified == modified)
        {
            result.files.push_back (*it->second);
            return;
        }
        if (isOnlineOnly (item.path()))
            return addProblem (text, "online-only: its content is not on this computer; download it and scan again");

        // A call above may have returned after a long hang, even while the process exits: JUCE's readers use function
        // static objects, so do not start one then. (A hang inside a reader remains.)
        if (state.cancelled)
            return;
        try
        {
            const auto properties = readAudioProperties (juce::File (fromUtf8 (text)), extensionOf (name) == "mp3");
            if (const auto* problem = std::get_if<std::string> (&properties))
                return addProblem (text, *problem);

            const auto& audio = std::get<AudioProperties> (properties);
            Entry entry;
            entry.file.path = std::move (text);
            entry.file.name = name;
            entry.file.folder = folder.text;
            entry.file.format = audio.format;
            entry.file.lengthSeconds = audio.lengthSeconds;
            entry.file.sampleRate = audio.sampleRate;
            entry.file.channels = audio.channels;
            entry.foldedName = foldCase (name);
            if (namesIgnoreCase)
                entry.foldedPath = foldCase (entry.file.path);
            entry.size = size;
            entry.modified = modified;
            result.files.push_back (std::move (entry));
        }
        catch (const std::exception&) // e.g. a damaged header that asks for more memory than there is
        {
            return addProblem (join (folder.text, name), "the file is damaged");
        }
        publishPartially();
    }

    ScanShared& shared;
    const bool namesIgnoreCase;
    ScanState& state;
    const std::shared_ptr<const FolderIndex> previous;
    std::unordered_map<std::string_view, const Entry*> known; ///< the previous index by path
    const ReadHook readHook;
    FolderIndex result;
    fs::path canonicalRoot;
    std::vector<FolderPath> folders;                  ///< still to scan
    std::set<std::pair<std::string, fs::path>> links; ///< linked folders still to scan, by path
    std::set<fs::path> visited;                       ///< canonical paths
    bool full = false;
    std::size_t fileLimit = 0; ///< ScanShared::maxFiles when `full` was set
    Clock::time_point nextPartialIndex = Clock::now() + partialIndexInterval;
};

/** The scan thread: scans the folder once. */
void runScan (ScanShared& shared, ScanState& state)
{
    ScanLock lock (shared);
    auto previous = state.index;
    auto hook = state.readHook;
    const auto namesIgnoreCase = shared.namesIgnoreCase;
    lock.unlock();
    try
    {
        Scanner (shared, state, std::move (previous), std::move (hook), namesIgnoreCase).run();
    }
    catch (const std::exception&)
    {
        auto failed = failedIndex (state.rootText, "the scan failed");
        lock.lock();
        failed = shared.publish (state, std::move (failed));
        lock.unlock(); // before the previous index is freed
    }

    lock.lock();
    state.running = false;
    state.slot = Slot::none;
    shared.wakeScans();
    shared.wakeCoordinator();
}

/** The background thread that decides which scans work, merges their indexes and frees what is no longer used. It
    never touches the disk, so it always ends soon after ScanShared::stopping is set.

    The message thread only takes references to the current MergedIndex for the duration of a query. Replaced ones are
    kept here until those are gone, so that freeing 200,000 files never happens on the message thread. */
class Coordinator
{
public:
    Coordinator (ScanShared& sharedToUse, std::shared_ptr<ScanShared> owner, std::function<void()> threadStartHook)
        : shared (sharedToUse)
        , sharedOwner (std::move (owner))
        , beforeThreadStart (std::move (threadStartHook))
    {
    }

    void run()
    {
        ScanLock lock (shared);
        while (!shared.stopping)
        {
            shared.wakeUp = false;
            auto removed = takeEndedRemovedScans();
            if (auto scans = assignSlots(); !scans.empty())
                start (std::move (scans), lock);
            if (shared.mergeWanted && (Clock::now() >= nextMerge || !isBusy()))
                merge (lock);

            lock.unlock();
            freeUnused (std::move (removed));
            lock.lock();

            const auto ready = [this] { return shared.wakeUp || shared.stopping; };
            if (shared.mergeWanted || isBusy() || !retired.empty())
                lock.waitFor (shared.coordinatorWakeUp, coordinatorPollInterval, ready);
            else
                lock.wait (shared.coordinatorWakeUp, ready);
        }
    }

private:
    using Scans = std::vector<std::shared_ptr<ScanState>>;

    /** True while a scan works or can start; a stalled one does not count. */
    [[nodiscard]] bool isBusy() const
    {
        return std::any_of (
            shared.scans.begin(), shared.scans.end(), [] (const auto& scan)
            { return scan->slot == Slot::held || scan->slot == Slot::wanted || (scan->requested && !scan->running); });
    }

    [[nodiscard]] Scans takeEndedRemovedScans()
    {
        const auto ended = std::stable_partition (shared.scans.begin(), shared.scans.end(),
                                                  [] (const auto& scan) { return !scan->cancelled || scan->running; });
        Scans removed (std::make_move_iterator (ended), std::make_move_iterator (shared.scans.end()));
        shared.scans.erase (ended, shared.scans.end());
        return removed;
    }

    /** Returns the scans that got a slot and need a thread. */
    [[nodiscard]] Scans assignSlots()
    {
        const auto now = Clock::now();
        std::size_t active = 0;
        for (const auto& scan : shared.scans)
        {
            if (scan->slot == Slot::held && now - scan->lastProgress.load() > stallLimit)
                scan->slot = Slot::lost;
            if (scan->slot == Slot::held)
                ++active;
        }
        for (const auto& scan : shared.scans) // first those that already work on something
            if (scan->slot == Slot::wanted && active < maxActiveScans)
            {
                scan->slot = Slot::held;
                scan->lastProgress = now;
                ++active;
                shared.wakeScans();
            }
        Scans toStart;
        for (const auto& scan : shared.scans)
            if (scan->requested && !scan->running && !scan->cancelled && active < maxActiveScans)
            {
                scan->requested = false;
                scan->running = true;
                scan->slot = Slot::held;
                scan->lastProgress = now;
                toStart.push_back (scan);
                ++active;
            }
        return toStart;
    }

    /** Without the lock: a new thread may take over the core at once, and the join waits until the thread of the
        previous scan, which is not `running` any more, has really ended. */
    void start (Scans scans, ScanLock& lock)
    {
        lock.unlock();
        std::erase_if (scans, [this] (const auto& scan) { return startThread (scan); });
        lock.lock();
        for (const auto& scan : scans) // no thread available
        {
            scan->running = false;
            scan->slot = Slot::none;
            unusedIndexes.push_back (shared.publish (*scan, failedIndex (scan->rootText, noThreadReason)));
        }
    }

    [[nodiscard]] bool startThread (const std::shared_ptr<ScanState>& scan) const
    {
        if (scan->thread.joinable())
            scan->thread.join();
        try
        {
            if (beforeThreadStart)
                beforeThreadStart();
            scan->thread = std::thread ([owner = sharedOwner, scan] { runScan (*owner, *scan); });
            return true;
        }
        catch (const std::system_error&)
        {
            return false;
        }
    }

    /** Builds the merged index without the lock and publishes it. */
    void merge (ScanLock& lock)
    {
        shared.mergeWanted = false;
        auto fresh = std::make_shared<MergedIndex>();
        Scans scans;
        for (const auto& scan : shared.scans)
            if (!scan->cancelled)
            {
                scans.push_back (scan);
                fresh->sources.push_back ({scan, scan->index, 0});
            }

        lock.unlock();
        const auto start = Clock::now();
        const bool complete = mergeFiles (*fresh);
        const auto end = Clock::now();
        // While scans work, merging takes at most about 1/6 of the time of one core.
        nextMerge = end + 5 * (end - start);
        lock.lock();

        if (!complete)
            return; // stopping
        for (std::size_t i = 0; i < scans.size(); ++i)
            if (scans[i]->index == fresh->sources[i].index)
                scans[i]->merged = true;
        retired.push_back (std::exchange (shared.merged, std::move (fresh)));
    }

    /** False if it was interrupted because the library is being destroyed. */
    [[nodiscard]] bool mergeFiles (MergedIndex& index)
    {
        using Item = MergedIndex::Item;
        auto& files = index.files;
        std::size_t total = 0;
        for (const auto& source : index.sources)
            total += source.index->files.size();
        files.reserve (total);

        std::vector<std::size_t> ends{0}; // of the sorted runs, at first one per source
        for (std::size_t i = 0; i < index.sources.size(); ++i)
        {
            for (const auto& entry : index.sources[i].index->files)
                files.push_back ({&entry, static_cast<std::uint32_t> (i), false});
            ends.push_back (files.size());
        }

        // Merging neighbours keeps files with equal names in the order of the sources (std::merge is stable).
        const auto at = [] (std::vector<Item>& items, std::size_t position)
        { return items.begin() + static_cast<std::ptrdiff_t> (position); };
        std::vector<Item> target (files.size());
        while (ends.size() > 2)
        {
            std::vector<std::size_t> mergedEnds{0};
            for (std::size_t run = 0; run + 1 < ends.size(); run += 2)
            {
                if (isStopping())
                    return false;
                const auto end = ends[std::min (run + 2, ends.size() - 1)];
                std::merge (at (files, ends[run]), at (files, ends[run + 1]), at (files, ends[run + 1]),
                            at (files, end), at (target, ends[run]),
                            [] (const Item& a, const Item& b) { return compare (*a.entry, *b.entry) < 0; });
                mergedEnds.push_back (end);
            }
            files.swap (target);
            ends = std::move (mergedEnds);
        }

        for (auto& source : index.sources)
        {
            source.firstFolder = index.numFolders;
            index.numFolders += static_cast<std::uint32_t> (source.index->folders.size());
        }
        index.folders.reserve (total);
        index.nameBegins.reserve (total + 1);
        index.sharedWithBefore.reserve (total);
        index.nameBegins.push_back (0);
        const Entry* before = nullptr;
        for (auto& item : files)
        {
            const auto& entry = *item.entry;
            item.sameFileAsBefore = before != nullptr && compare (*before, entry) == 0;
            index.listsFilesTwice = index.listsFilesTwice || item.sameFileAsBefore;
            index.folders.push_back (index.sources[item.source].firstFolder + entry.folderNumber);
            index.sharedWithBefore.push_back (before != nullptr ? sharedLength (before->foldedName, entry.foldedName)
                                                                : std::uint16_t{0});
            index.names += entry.foldedName;
            index.names += '\n';
            index.nameBegins.push_back (
                static_cast<std::uint32_t> (index.names.size())); // 200,000 names of at most 1 KB fit
            before = &entry;
        }
        for (const auto c : index.names)
            ++index.byteCounts[static_cast<unsigned char> (c)];
        return true;
    }

    /** The number of equal bytes at the beginning of both names (or less, for absurdly long names). */
    [[nodiscard]] static std::uint16_t sharedLength (std::string_view a, std::string_view b)
    {
        const auto longest = std::min<std::size_t> ({a.size(), b.size(), std::numeric_limits<std::uint16_t>::max()});
        std::size_t length = 0;
        while (length < longest && a[length] == b[length])
            ++length;
        return static_cast<std::uint16_t> (length);
    }

    [[nodiscard]] bool isStopping() const
    {
        const std::scoped_lock lock (shared.mutex);
        return shared.stopping;
    }

    void freeUnused (Scans removed)
    {
        for (const auto& scan : removed)
            if (scan->thread.joinable())
                scan->thread.join(); // has ended
        unusedIndexes.clear();
        // Nobody can take a new reference to a retired index, so the last one found here stays the last one.
        std::erase_if (retired, [] (const auto& index) { return index.use_count() == 1; });
    }

    ScanShared& shared;
    const std::shared_ptr<ScanShared> sharedOwner; ///< for the scan threads
    const std::function<void()> beforeThreadStart;
    Clock::time_point nextMerge = Clock::now();
    std::vector<std::shared_ptr<const MergedIndex>> retired;
    std::vector<std::shared_ptr<const FolderIndex>> unusedIndexes;
};
} // namespace

//==============================================================================
SampleLibrary::SampleLibrary (tracktion::Engine& engineToUse)
    : engine (engineToUse)
    , shared (std::make_shared<ScanShared>())
{
    if (const auto xml = engine.getPropertyStorage().getPropertiesFile().getXmlValue (sampleFoldersKey))
        for (const auto* element : xml->getChildWithTagNameIterator ("FOLDER"))
            if (const auto path = element->getStringAttribute ("path");
                juce::File::isAbsolutePath (path) && !hasFolder (juce::File (path)) && scans.size() < maxSampleFolders)
                scans.push_back (std::make_shared<ScanState> (juce::File (path)));
    rescan();
}

SampleLibrary::~SampleLibrary()
{
    ScanLock lock (*shared);
    shared->stopping = true;
    shared->wakeCoordinator(); // cancel() does not if no folder is left
    for (const auto& scan : shared->scans)
        shared->cancel (*scan);
    lock.unlock();
    if (coordinator.joinable())
        coordinator.join();

    lock.lock();
    const auto ended = [this] {
        return std::none_of (shared->scans.begin(), shared->scans.end(),
                             [] (const auto& scan) { return scan->running; });
    };
    lock.waitFor (shared->scansChanged, shutdownTimeout, ended);
    const auto remaining = std::exchange (shared->scans, {});
    const auto merged = std::exchange (shared->merged, std::make_shared<MergedIndex>());
    std::vector<std::thread> endedThreads;
    for (const auto& scan : remaining)
    {
        if (!scan->thread.joinable())
            continue;
        if (scan->running)
            scan->thread.detach(); // hangs in a file system call; it shares only `shared` and `scan`
        else
            endedThreads.push_back (std::move (scan->thread));
    }
    lock.unlock();
    for (auto& thread : endedThreads)
        thread.join();
}

bool SampleLibrary::hasFolder (const juce::File& folder) const
{
    return std::any_of (scans.begin(), scans.end(), [&folder] (const auto& scan) { return scan->folder == folder; });
}

bool SampleLibrary::contains (const juce::File& path) const
{
    return std::any_of (scans.begin(), scans.end(),
                        [&path] (const auto& scan) { return path == scan->folder || path.isAChildOf (scan->folder); });
}

std::vector<juce::File> SampleLibrary::folderList() const
{
    std::vector<juce::File> list;
    for (const auto& scan : scans)
        list.push_back (scan->folder);
    return list;
}

bool SampleLibrary::store (const std::vector<juce::File>& folders)
{
    auto& settings = engine.getPropertyStorage().getPropertiesFile();
    const auto write = [&settings] (const std::vector<juce::File>& list)
    {
        juce::XmlElement xml ("SAMPLE_FOLDERS");
        for (const auto& folder : list)
            xml.createNewChildElement ("FOLDER")->setAttribute ("path", folder.getFullPathName());
        settings.setValue (sampleFoldersKey, &xml);
    };
    write (folders);
    if (storeSettings (engine)) // now: a kill after the command loses the change only if storing it takes over 20 ms
        return true;
    write (folderList()); // the state before
    return false;
}

bool SampleLibrary::add (const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    auto list = folderList();
    list.push_back (folder);
    if (!store (list))
        return false;
    scans.push_back (std::make_shared<ScanState> (folder));
    rescan (folder);
    return true;
}

bool SampleLibrary::remove (const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    auto list = folderList();
    const auto position = std::find (list.begin(), list.end(), folder);
    if (position == list.end())
        return true;
    const auto index = position - list.begin();
    list.erase (position);
    if (!store (list))
        return false;

    // Drops this reference before the coordinator can drop the others: the index must not be freed here.
    const ScanLock lock (*shared);
    shared->cancel (*scans[static_cast<std::size_t> (index)]);
    scans.erase (scans.begin() + index);
    return true;
}

void SampleLibrary::rescan (const std::optional<juce::File>& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    ScanLock lock (*shared);
    shared->maxFiles = maxFiles;
    shared->namesIgnoreCase = namesIgnoreCase;
    for (const auto& scan : scans)
        if (!folder || scan->folder == *folder)
        {
            scan->requested = true; // again if it is running
            scan->readHook = readHookForTests;
            if (std::find (shared->scans.begin(), shared->scans.end(), scan) == shared->scans.end())
                shared->scans.push_back (scan);
        }
    shared->wakeCoordinator();
    if (coordinator.joinable() || scans.empty())
        return;

    lock.unlock();
    try
    {
        if (threadStartHookForTests)
            threadStartHookForTests();
        coordinator =
            std::thread ([owner = shared, hook = threadStartHookForTests] { Coordinator (*owner, owner, hook).run(); });
    }
    catch (const std::system_error&)
    {
        lock.lock();
        for (const auto& scan : scans)
        {
            scan->requested = false;
            (void)shared->publish (*scan, failedIndex (scan->rootText, noThreadReason));
            scan->merged = true; // it holds no files
        }
    }
}

schema::SampleFolders SampleLibrary::folders()
{
    schema::SampleFolders result;
    result.scanning = false;
    const std::scoped_lock lock (shared->mutex); // no reference to an index leaves it: see Coordinator
    for (const auto& scan : scans)
    {
        const auto& index = scan->index;
        const auto scanning = scan->isScanning();
        schema::SampleFolder folder;
        folder.path = toStd (scan->folder);
        folder.name = displayName (scan->folder);
        folder.state = index->state;
        folder.scanning = scanning;
        folder.fileCount = static_cast<std::int64_t> (index->files.size());
        folder.problemCount = index->problemCount;
        folder.problems = index->problems;
        result.scanning = result.scanning || scanning;
        result.folders.push_back (std::move (folder));
    }
    return result;
}

namespace
{
std::vector<std::string> searchWords (const std::string& text)
{
    juce::StringArray tokens;
    tokens.addTokens (fromUtf8 (foldCase (text)), false);
    std::vector<std::string> words;
    for (const auto& token : tokens)
        if (token.isNotEmpty())
            words.push_back (token.toStdString());
    return words;
}

/** Finds the files whose name contains every word, by searching MergedIndex::names as one text per word. The names are
    sorted, so many begin like the one before: if all words were found in that part, the file matches without a search.
    This and search() run on the message thread and may visit 200,000 files, also in builds without optimization: hence
    the plain pointers, and memchr and memcmp instead of std::string::find. */
class NameSearch
{
public:
    /** The matching files from `begin` to before `end`; empty if there are no more. */
    struct Run
    {
        std::size_t begin = 0;
        std::size_t end = 0;
    };

    NameSearch (const MergedIndex& indexToSearch, std::vector<std::string> wordsToFind)
        : numFiles (indexToSearch.files.size())
        , names (indexToSearch.names.data())
        , namesSize (indexToSearch.names.size())
        , nameBegins (indexToSearch.nameBegins.data())
        , sharedWithBefore (indexToSearch.sharedWithBefore.data())
        , texts (std::move (wordsToFind))
    {
        for (const auto& text : texts)
        {
            const auto rarer = [&indexToSearch] (char x, char y)
            {
                const auto& counts = indexToSearch.byteCounts;
                return counts[static_cast<unsigned char> (x)] < counts[static_cast<unsigned char> (y)];
            };
            const auto rarest = std::min_element (text.begin(), text.end(), rarer) - text.begin();
            words.push_back ({text.data(), text.size(), static_cast<std::size_t> (rarest), namesSize});
        }
        for (auto& word : words)
            if (word.position = find (word, 0); word.position == namesSize)
                break; // no name matches, so do not look for the other words
    }

    /** The first matches at or after `file`. Call it with increasing numbers. */
    [[nodiscard]] Run next (std::size_t file)
    {
        if (words.empty())
            return {file, numFiles};

        const auto* const begins = nameBegins;
        const auto last = numFiles;
        auto* const firstWord = words.data();
        const auto* const lastWord = firstWord + words.size();
        std::size_t wordsEnd = 0; // where the last of the words ends in the name of `file`
        for (auto* word = firstWord; word != lastWord;)
        {
            if (file >= last)
                return {last, last};
            const std::size_t nameBegin = begins[file];
            if (word->position < nameBegin)
                word->position = find (*word, nameBegin);
            if (word->position == namesSize)
                return {last, last};
            if (word->position < begins[file + 1])
            {
                if (const auto end = word->position + word->length - nameBegin; end > wordsEnd)
                    wordsEnd = end;
                ++word;
                continue;
            }
            while (begins[file + 1] <= word->position)
                ++file;
            word = firstWord; // another file: look for all words again
            wordsEnd = 0;
        }

        const auto* const shared = sharedWithBefore;
        auto end = file + 1;
        while (end < last && shared[end] >= wordsEnd)
            ++end;
        return {file, end};
    }

private:
    struct Word
    {
        const char* text = nullptr;
        std::size_t length = 0;
        std::size_t rarest = 0;   ///< which of its bytes is the rarest in the names
        std::size_t position = 0; ///< its next place in `names`, or namesSize
    };

    /** The first place of `word` in the names at or after `from`, or namesSize. */
    [[nodiscard]] std::size_t find (const Word& word, std::size_t from) const
    {
        const auto* const text = word.text;
        const auto length = word.length;
        const auto rarest = word.rarest;
        if (namesSize - from < length)
            return namesSize;
        const auto* position = names + from + rarest;
        const auto* const end = names + namesSize - (length - rarest) + 1;
        while (position < end)
        {
            position = static_cast<const char*> (
                std::memchr (position, text[rarest], static_cast<std::size_t> (end - position)));
            if (position == nullptr)
                break;
            if (std::memcmp (position - rarest, text, length) == 0)
                return static_cast<std::size_t> (position - names) - rarest;
            ++position;
        }
        return namesSize;
    }

    const std::size_t numFiles;
    const char* const names;
    const std::size_t namesSize;
    const std::uint32_t* const nameBegins;
    const std::uint16_t* const sharedWithBefore;
    const std::vector<std::string> texts;
    std::vector<Word> words; ///< refer to `texts`
};
} // namespace

schema::SamplesSearchResult SampleLibrary::search (const Query& query)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    schema::SamplesSearchResult result;
    result.offset = static_cast<std::int64_t> (query.offset);
    result.total = 0;
    std::shared_ptr<const MergedIndex> index;
    {
        const std::scoped_lock lock (shared->mutex);
        index = shared->merged;
        result.scanning =
            std::any_of (scans.begin(), scans.end(), [] (const auto& scan) { return scan->isScanning(); });
    }

    // What to do with the files of each folder, by its number in MergedIndex::folders.
    enum FolderUse : char
    {
        ignored,  // as if the source did not exist
        unwanted, // not asked for
        wanted,
    };
    bool everyFileWanted = !query.folder && !index->listsFilesTwice;
    std::vector<char> folderUses (index->numFolders, ignored);
    const auto wantedFolder = query.folder ? toStd (*query.folder) : std::string();
    for (const auto& [scan, source, firstFolder] : index->sources)
    {
        if (scan->cancelled)
        {
            everyFileWanted = false;
            continue;
        }
        if (!query.folder)
        {
            std::fill_n (folderUses.data() + firstFolder, source->folders.size(), static_cast<char> (wanted));
            continue;
        }
        const auto* folder = source->find (wantedFolder);
        if (folder == nullptr)
            continue; // holds no audio files (yet)
        for (const auto& [path, node] : source->folders)
            folderUses[firstFolder + node.number] =
                path == *folder || (query.recursive && isInside (path, *folder)) ? wanted : unwanted;
    }

    const auto* const files = index->files.data();
    const auto numFiles = index->files.size();
    std::size_t total = 0;
    const auto addToPage = [&] (std::size_t file) { result.files.push_back (files[file].entry->file); };

    NameSearch names (*index, searchWords (query.text));
    if (everyFileWanted)
    {
        for (auto run = names.next (0); run.begin < numFiles; run = names.next (run.end))
        {
            // The part of the run that is on the page.
            const auto pageEnd = query.offset + query.limit;
            const auto length = run.end - run.begin;
            const auto to = std::min (length, pageEnd - std::min (pageEnd, total));
            for (auto i = query.offset - std::min (query.offset, total); i < to; ++i)
                addToPage (run.begin + i);
            total += length;
        }
        result.total = static_cast<std::int64_t> (total);
        return result;
    }

    const auto* const folders = index->folders.data();
    const auto* const uses = folderUses.data();
    const auto listsFilesTwice = index->listsFilesTwice;
    constexpr auto noSource = std::numeric_limits<std::uint32_t>::max();
    auto fileSource = noSource; // the source that lists the current file
    for (auto run = names.next (0); run.begin < numFiles; run = names.next (run.end))
        for (auto i = run.begin; i < run.end; ++i)
        {
            const auto use = uses[folders[i]];
            if (listsFilesTwice)
            {
                // Nested sample folders list a file more than once (and all these items match the same words): the
                // first source that is still there counts.
                const auto& item = files[i];
                if (!item.sameFileAsBefore)
                    fileSource = noSource;
                if (use == ignored || (fileSource != noSource && fileSource != item.source))
                    continue;
                fileSource = item.source;
            }
            if (use != wanted)
                continue;
            if (total >= query.offset && result.files.size() < query.limit)
                addToPage (i);
            ++total;
        }
    result.total = static_cast<std::int64_t> (total);
    return result;
}

schema::SamplesListSubfoldersResult SampleLibrary::subfolders (const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    schema::SamplesListSubfoldersResult result;
    result.path = toStd (folder);
    result.fileCount = 0;
    result.scanning = false;

    std::shared_ptr<const MergedIndex> merged;
    {
        const std::scoped_lock lock (shared->mutex);
        merged = shared->merged;
        for (const auto& scan : scans)
            if (folder == scan->folder || folder.isAChildOf (scan->folder))
                result.scanning = result.scanning || scan->isScanning();
    }

    for (const auto& [scan, index, firstFolder] : merged->sources)
    {
        const auto* path = scan->cancelled ? nullptr : index->find (result.path);
        if (path == nullptr)
            continue;
        const auto& node = index->folders.at (*path);
        result.path = *path;
        result.fileCount = node.files;
        for (const auto& subfolder : node.subfolders)
        {
            const auto& child = index->folders.at (subfolder);
            schema::SampleSubfolder item;
            item.path = subfolder;
            item.name = subfolder.substr (subfolder.rfind (separator) + 1);
            item.fileCount = child.totalFiles;
            item.subfolderCount = static_cast<std::int64_t> (child.subfolders.size());
            result.folders.push_back (std::move (item));
        }
        break; // the first of nested sample folders that knows this folder answers
    }
    return result;
}
} // namespace vibe::samples
