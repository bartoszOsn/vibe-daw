#include "vibe/samples/SampleLibrary.h"

#include "vibe/model/AudioFiles.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <iterator>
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
    std::uintmax_t size = 0;
    fs::file_time_type modified;
};

bool byName (const Entry& a, const Entry& b)
{
    if (const auto order = a.foldedName.compare (b.foldedName); order != 0)
        return order < 0;
    return a.file.path < b.file.path;
}

std::string displayName (const juce::File& folder)
{
    const auto name = folder.getFileName(); // empty for a drive ("D:\")
    return (name.isEmpty() ? folder.getFullPathName() : name).toStdString();
}
} // namespace

std::string foldCase (std::string_view text)
{
    if (std::all_of (text.begin(), text.end(), [] (char c) { return static_cast<unsigned char> (c) < 0x80; }))
    {
        std::string folded (text);
        for (auto& c : folded)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char> (c + ('a' - 'A'));
        return folded;
    }

    auto source = fromUtf8 (text);
#if JUCE_MAC
    source = source.convertToPrecomposedUnicode(); // file names may be stored decomposed ("e" + accent)
#endif
    juce::String folded;
    folded.preallocateBytes (text.size() + 1);
    for (auto p = source.getCharPointer(); !p.isEmpty();)
    {
        auto c = static_cast<std::uint32_t> (p.getAndAdvance());
        const auto in = [c] (std::uint32_t first, std::uint32_t last) { return c >= first && c <= last; };
        const bool even = c % 2 == 0;
        if (in ('A', 'Z') || (in (0x00c0, 0x00de) && c != 0x00d7) || (in (0x0391, 0x03a9) && c != 0x03a2) ||
            in (0x0410, 0x042f)) // ASCII, Latin-1, Greek, Cyrillic
            c += 32;
        else if (in (0x0400, 0x040f)) // Cyrillic with diacritics
            c += 80;
        else if (c == 0x0130) // I with dot
            c = 'i';
        else if (c == 0x0178) // Y with diaeresis
            c = 0x00ff;
        else if ((even && (in (0x0100, 0x0137) || in (0x014a, 0x0177) || in (0x1e00, 0x1e95) || in (0x1ea0, 0x1eff))) ||
                 (!even && (in (0x0139, 0x0148) || in (0x0179, 0x017e)))) // Latin Extended: upper/lower pairs
            c += 1;
        folded << juce::String::charToString (static_cast<juce::juce_wchar> (c));
    }
    return folded.toStdString();
}

//==============================================================================
struct FolderIndex
{
    struct Folder
    {
        std::int64_t files = 0;              ///< directly in the folder
        std::int64_t totalFiles = 0;         ///< with all subfolders
        std::vector<std::string> subfolders; ///< paths of the direct subfolders, by name
    };

    schema::SampleFolderState state = schema::SampleFolderState::pending;
    std::vector<Entry> files;              ///< by name
    std::map<std::string, Folder> folders; ///< by path: the sample folder and every subfolder that holds files
    std::vector<schema::SampleProblem> problems;
    std::int64_t problemCount = 0;

    /** Sorts the files and builds the folder tree. */
    void finish (const std::string& root)
    {
        std::sort (files.begin(), files.end(), byName);
        for (const auto& entry : files)
        {
            ++folders[entry.file.folder].files;
            for (auto folder = entry.file.folder;; folder = parentFolder (folder, root))
            {
                ++folders[folder].totalFiles;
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
    }
};

namespace
{
using ReadHook = std::function<void (const fs::path&)>;

/** What a scan thread shares with its FolderScan. Holds no reference to the engine, so a thread that hangs in a file
    system call may outlive everything else. */
struct ScanState
{
    ScanState (const juce::File& folder, std::string text)
        : root (toPath (folder))
        , rootText (std::move (text))
    {
    }

    const fs::path root;
    const std::string rootText;
    std::atomic<bool> cancelled{false};

    std::mutex mutex; // held only to copy the members below
    std::condition_variable ended;
    bool running = false;
    bool again = false; ///< scan once more after the running scan
    ReadHook readHook;
    std::shared_ptr<const FolderIndex> index = std::make_shared<FolderIndex>();

    void publish (std::shared_ptr<const FolderIndex> newIndex)
    {
        {
            const std::scoped_lock lock (mutex);
            index.swap (newIndex);
        }
        // The previous index (if nobody else uses it) is freed here, outside the lock.
    }
};

/** One scan of a sample folder, on the scan thread. */
class Scanner
{
public:
    Scanner (ScanState& stateToUse, std::shared_ptr<const FolderIndex> previousIndex, ReadHook hook)
        : state (stateToUse)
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

    void addProblem (const std::string& path, std::string reason)
    {
        ++result.problemCount;
        if (result.problems.size() < maxReportedProblems)
            result.problems.push_back ({path, std::move (reason)});
    }

    void finish (schema::SampleFolderState newState)
    {
        result.state = newState;
        result.finish (state.rootText);
        state.publish (std::make_shared<FolderIndex> (std::move (result)));
    }

    /** During the first scan: lets clients see the files found so far. Copying and sorting them takes at most about
        5 % of the scan's time. */
    void publishPartially()
    {
        const auto now = std::chrono::steady_clock::now();
        if (previous->state != schema::SampleFolderState::pending || now < nextPartialIndex)
            return;
        auto partial = std::make_shared<FolderIndex> (result);
        partial->finish (state.rootText);
        state.publish (std::move (partial));
        const auto end = std::chrono::steady_clock::now();
        nextPartialIndex = end + std::max<std::chrono::steady_clock::duration> (partialIndexInterval, 20 * (end - now));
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
        if (result.files.size() >= maxFilesPerFolder)
        {
            full = true;
            return addProblem (state.rootText, "only the first " + std::to_string (maxFilesPerFolder) +
                                                   " files are listed; add its subfolders instead");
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
    std::chrono::steady_clock::time_point nextPartialIndex = std::chrono::steady_clock::now() + partialIndexInterval;
};

void runScans (const std::shared_ptr<ScanState>& state)
{
    for (;;)
    {
        std::shared_ptr<const FolderIndex> previous;
        ReadHook hook;
        {
            const std::scoped_lock lock (state->mutex);
            previous = state->index;
            hook = state->readHook;
        }
        try
        {
            Scanner (*state, std::move (previous), std::move (hook)).run();
        }
        catch (const std::exception&)
        {
            auto failed = std::make_shared<FolderIndex>();
            failed->state = schema::SampleFolderState::unreadable;
            failed->problemCount = 1;
            failed->problems.push_back ({state->rootText, "the scan failed"});
            state->publish (std::move (failed));
        }

        const std::scoped_lock lock (state->mutex);
        if (state->cancelled || !std::exchange (state->again, false))
        {
            state->running = false;
            state->ended.notify_all();
            return;
        }
    }
}
} // namespace

//==============================================================================
/** Message thread side of one sample folder. */
class FolderScan final
{
public:
    explicit FolderScan (const juce::File& folderToScan)
        : folder (folderToScan)
        , state (std::make_shared<ScanState> (folderToScan, toStd (folderToScan)))
    {
    }

    /** Cancels a running scan, but never waits for it (see waitUntilEnded()): a thread still running is detached. */
    ~FolderScan()
    {
        cancel();
        if (!thread.joinable())
            return;
        if (hasEnded())
            thread.join();
        else
            thread.detach(); // hangs in a file system call; it shares only `state`
    }

    FolderScan (const FolderScan&) = delete;
    FolderScan& operator= (const FolderScan&) = delete;

    const juce::File folder;

    void start (const ReadHook& hook)
    {
        {
            const std::scoped_lock lock (state->mutex);
            state->readHook = hook;
            if (state->running)
            {
                state->again = true;
                return;
            }
            state->running = true;
        }
        if (thread.joinable())
            thread.join(); // has ended
        try
        {
            thread = std::thread ([shared = state] { runScans (shared); });
        }
        catch (const std::system_error&)
        {
            const std::scoped_lock lock (state->mutex);
            state->running = false; // no thread available; the previous index stays
        }
    }

    void cancel() noexcept { state->cancelled = true; }

    [[nodiscard]] bool hasEnded() const
    {
        const std::scoped_lock lock (state->mutex);
        return !state->running;
    }

    void waitUntilEnded (std::chrono::steady_clock::time_point deadline) const
    {
        std::unique_lock lock (state->mutex);
        state->ended.wait_until (lock, deadline, [this] { return !state->running; });
    }

    struct Snapshot
    {
        std::shared_ptr<const FolderIndex> index; // never null
        bool scanning = false;
    };

    [[nodiscard]] Snapshot snapshot() const
    {
        const std::scoped_lock lock (state->mutex);
        return {state->index, state->running};
    }

private:
    const std::shared_ptr<ScanState> state;
    std::thread thread;
};

//==============================================================================
struct SampleLibrary::MergedIndex
{
    std::vector<std::shared_ptr<const FolderIndex>> sources; ///< keeps the entries alive
    std::vector<const Entry*> files;
};

SampleLibrary::SampleLibrary (tracktion::Engine& engineToUse)
    : engine (engineToUse)
    , mergedIndex (std::make_unique<MergedIndex>())
{
    if (const auto xml = engine.getPropertyStorage().getPropertiesFile().getXmlValue (sampleFoldersKey))
        for (const auto* element : xml->getChildWithTagNameIterator ("FOLDER"))
            if (const auto path = element->getStringAttribute ("path");
                juce::File::isAbsolutePath (path) && !hasFolder (juce::File (path)) && scans.size() < maxSampleFolders)
                scans.push_back (std::make_unique<FolderScan> (juce::File (path)));
    rescan();
}

SampleLibrary::~SampleLibrary()
{
    std::move (scans.begin(), scans.end(), std::back_inserter (cancelledScans));
    for (const auto& scan : cancelledScans)
        scan->cancel();
    const auto deadline = std::chrono::steady_clock::now() + shutdownTimeout;
    for (const auto& scan : cancelledScans)
        scan->waitUntilEnded (deadline);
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
    if (settings.saveIfNeeded()) // now: a kill right after the command must not lose the change
        return true;
    write (folderList()); // the state before
    return false;
}

bool SampleLibrary::add (const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    releaseEndedScans();
    auto list = folderList();
    list.push_back (folder);
    if (!store (list))
        return false;
    scans.push_back (std::make_unique<FolderScan> (folder));
    scans.back()->start (readHookForTests);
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

    const auto scan = scans.begin() + index;
    (*scan)->cancel();
    cancelledScans.push_back (std::move (*scan));
    scans.erase (scan);
    releaseEndedScans();
    return true;
}

void SampleLibrary::releaseEndedScans()
{
    std::erase_if (cancelledScans, [] (const auto& scan) { return scan->hasEnded(); });
}

void SampleLibrary::rescan (const std::optional<juce::File>& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    releaseEndedScans();
    for (const auto& scan : scans)
        if (!folder || scan->folder == *folder)
            scan->start (readHookForTests);
}

schema::SampleFolders SampleLibrary::folders()
{
    schema::SampleFolders result;
    result.scanning = false;
    for (const auto& scan : scans)
    {
        const auto [index, scanning] = scan->snapshot();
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

const SampleLibrary::MergedIndex& SampleLibrary::merged()
{
    std::vector<std::shared_ptr<const FolderIndex>> sources;
    for (const auto& scan : scans)
        sources.push_back (scan->snapshot().index);
    if (sources == mergedIndex->sources)
        return *mergedIndex;

    auto fresh = std::make_unique<MergedIndex>();
    const auto less = [] (const Entry* a, const Entry* b) { return byName (*a, *b); };
    for (const auto& source : sources)
    {
        std::vector<const Entry*> files;
        files.reserve (source->files.size());
        for (const auto& entry : source->files)
            files.push_back (&entry);
        if (fresh->files.empty())
        {
            fresh->files = std::move (files);
            continue;
        }
        std::vector<const Entry*> both;
        both.reserve (fresh->files.size() + files.size());
        std::merge (fresh->files.begin(), fresh->files.end(), files.begin(), files.end(), std::back_inserter (both),
                    less);
        fresh->files = std::move (both);
    }
    // A file of two nested sample folders is in both indexes; equal paths are neighbours in this order.
    fresh->files.erase (std::unique (fresh->files.begin(), fresh->files.end(),
                                     [] (const Entry* a, const Entry* b) { return a->file.path == b->file.path; }),
                        fresh->files.end());
    fresh->sources = std::move (sources);
    mergedIndex = std::move (fresh);
    return *mergedIndex;
}

namespace
{
/** The path of `folder` as `index` spells it (file names ignore case on Windows and macOS). */
std::optional<std::string> findFolder (const FolderIndex& index, const std::string& folder)
{
    if (index.folders.contains (folder))
        return folder;
    if (!juce::File::areFileNamesCaseSensitive())
        for (const auto& [path, unused] : index.folders)
            if (path.size() == folder.size() && foldCase (path) == foldCase (folder))
                return path;
    return std::nullopt;
}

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
} // namespace

schema::SamplesSearchResult SampleLibrary::search (const Query& query)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    schema::SamplesSearchResult result;
    result.offset = static_cast<std::int64_t> (query.offset);
    result.total = 0;
    result.scanning =
        std::any_of (scans.begin(), scans.end(), [] (const auto& scan) { return scan->snapshot().scanning; });

    const auto& index = merged();
    std::optional<std::string> folder;
    if (query.folder)
    {
        for (const auto& source : index.sources)
            if (folder = findFolder (*source, toStd (*query.folder)); folder)
                break;
        if (!folder)
            return result; // holds no audio files (yet)
    }

    const auto words = searchWords (query.text);
    for (const auto* entry : index.files)
    {
        const auto& file = entry->file;
        if (folder && file.folder != *folder && !(query.recursive && isInside (file.folder, *folder)))
            continue;
        if (!std::all_of (words.begin(), words.end(), [entry] (const std::string& word)
                          { return entry->foldedName.find (word) != std::string::npos; }))
            continue;
        const auto position = static_cast<std::size_t> (result.total++);
        if (position >= query.offset && result.files.size() < query.limit)
            result.files.push_back (file);
    }
    return result;
}

schema::SamplesListSubfoldersResult SampleLibrary::subfolders (const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    schema::SamplesListSubfoldersResult result;
    result.path = toStd (folder);
    result.fileCount = 0;
    result.scanning = false;

    bool found = false;
    for (const auto& scan : scans)
    {
        if (!(folder == scan->folder || folder.isAChildOf (scan->folder)))
            continue;
        const auto [index, scanning] = scan->snapshot();
        result.scanning = result.scanning || scanning;
        const auto path = found ? std::nullopt : findFolder (*index, toStd (folder));
        if (!path)
            continue; // else the first of nested sample folders that knows this folder answers
        found = true;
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
    }
    return result;
}
} // namespace vibe::samples
