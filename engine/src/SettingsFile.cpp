#include "vibe/SettingsFile.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#if !JUCE_WINDOWS
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vibe
{
namespace
{
constexpr int saveDelayMilliseconds = 2000;
/** Wait::briefly: normally the journal needs 0.1 ms. A command may block the message thread for 50 ms at most. */
constexpr std::chrono::milliseconds longestBriefWait{20};

juce::PropertiesFile::Options fileOptions()
{
    juce::PropertiesFile::Options options;
    options.millisecondsBeforeSaving = saveDelayMilliseconds; // starts the timer after a change
    options.storageFormat = juce::PropertiesFile::storeAsXML;
    return options;
}

/** FNV-1a. */
juce::int64 checksum (const void* data, std::size_t size)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < size; ++i)
        hash = (hash ^ static_cast<const std::uint8_t*> (data)[i]) * 1099511628211ull;
    return static_cast<juce::int64> (hash);
}

//==============================================================================
// Settings.xml is what juce::PropertiesFile writes and reads (saveAsXml, loadAsXml), plus an attribute of the root
// element: the number of the last journal record that the file replaces, and a checksum of the file without the
// attribute. Older builds ignore the attribute and write the file without it, and a file that was edited by hand has
// the wrong checksum, so both can be told from a file that belongs to the journal.
constexpr std::string_view rootTag = "<PROPERTIES";
constexpr std::string_view markStart = " journal=\"";
constexpr std::size_t digits = 16;
constexpr std::size_t markSize = markStart.size() + digits + 1 + digits + 1;

std::string markFor (juce::int64 number, const std::string& unmarkedText)
{
    const auto hex = [] (juce::int64 value)
    { return juce::String::toHexString (value).paddedLeft ('0', static_cast<int> (digits)).toStdString(); };
    return std::string (markStart) + hex (number) + "-" + hex (checksum (unmarkedText.data(), unmarkedText.size())) +
           "\"";
}

/** Replaces the file only when the new one is complete: on a full disk, a write can stop halfway without an error. */
bool writeFile (const juce::File& file, const juce::StringPairArray& values, juce::int64 number)
{
    juce::XmlElement document ("PROPERTIES");
    for (int i = 0; i < values.size(); ++i)
    {
        auto* element = document.createNewChildElement ("VALUE");
        element->setAttribute ("name", values.getAllKeys()[i]);
        if (auto xml = juce::parseXML (values.getAllValues()[i]))
            element->addChildElement (xml.release());
        else
            element->setAttribute ("val", values.getAllValues()[i]);
    }
    juce::MemoryOutputStream stream;
    document.writeTo (stream, {});
    std::string text (static_cast<const char*> (stream.getData()), stream.getDataSize());
    text.insert (text.find (rootTag) + rootTag.size(), markFor (number, text));

    if (file.isDirectory() || !file.getParentDirectory().createDirectory())
        return false;
    const juce::TemporaryFile temporary (file);
    {
        juce::FileOutputStream output (temporary.getFile());
        if (!output.openedOk() || !output.write (text.data(), text.size()))
            return false;
        output.flush(); // to the disk
        if (output.getStatus().failed())
            return false;
    }
    return temporary.getFile().getSize() == static_cast<juce::int64> (text.size()) &&
           temporary.overwriteTargetFileWithTemporary();
}

struct FileContent
{
    enum class State
    {
        missing,
        damaged, ///< or it cannot be read
        foreign, ///< written by an older build or by hand
        ours,
    };
    State state = State::missing;
    juce::StringPairArray values{false};
    juce::int64 number = 0; ///< of the last journal record that the file replaces, if it is ours
};

FileContent readFile (const juce::File& file)
{
    FileContent content;
    if (!file.exists())
        return content;
    content.state = FileContent::State::damaged;
    juce::MemoryBlock data;
    if (!file.loadFileAsData (data))
        return content;
    const auto document = juce::parseXML (juce::MemoryInputStream (data, false).readEntireStreamAsString());
    if (document == nullptr || !document->hasTagName ("PROPERTIES"))
        return content;
    for (const auto* element : document->getChildWithTagNameIterator ("VALUE"))
        if (const auto name = element->getStringAttribute ("name"); name.isNotEmpty())
        {
            const auto* xml = element->getFirstChildElement();
            content.values.set (name, xml != nullptr
                                          ? xml->toString (juce::XmlElement::TextFormat().singleLine().withoutHeader())
                                          : element->getStringAttribute ("val"));
        }

    content.state = FileContent::State::foreign;
    std::string text (static_cast<const char*> (data.getData()), data.getSize());
    const auto root = text.find (rootTag);
    if (root == std::string::npos || text.size() < root + rootTag.size() + markSize)
        return content;
    const auto mark = text.substr (root + rootTag.size(), markSize);
    text.erase (root + rootTag.size(), markSize);
    const auto number = juce::String (mark.substr (markStart.size(), digits)).getHexValue64();
    if (mark == markFor (number, text))
    {
        content.state = FileContent::State::ours;
        content.number = number;
    }
    return content;
}

//==============================================================================
// The journal: the settings of each store() since Settings.xml was last up to date. A record is a header (magic
// number, record number, size and checksum of the content) and the settings. Records follow each other with rising
// numbers; what comes after the last one is left over from earlier use. Numbers are never used twice in a folder, so
// a record is newer than Settings.xml exactly if its number is higher than the one in the file.
constexpr int magicNumber = 0x4a534256; // "VBSJ"
constexpr std::size_t headerSize = 28;

struct JournalContent
{
    std::optional<juce::StringPairArray> values; ///< of the last complete record
    juce::int64 number = 0;                      ///< of the last complete record
    juce::int64 end = 0;                         ///< of the last complete record in the file
};

/** Works also while another engine uses the journal. */
JournalContent readJournal (const juce::File& file)
{
    JournalContent content;
    juce::MemoryBlock data;
    if (!file.existsAsFile())
        return content;
    file.loadFileAsData (data);
    juce::MemoryInputStream input (data, false);
    while (input.getNumBytesRemaining() >= static_cast<juce::int64> (headerSize))
    {
        const auto magic = input.readInt();
        const auto number = input.readInt64();
        const auto size = input.readInt64();
        const auto expected = input.readInt64();
        const auto start = input.getPosition();
        if (magic != magicNumber || number <= content.number || size < 4 || size > input.getNumBytesRemaining() ||
            checksum (juce::addBytesToPointer (data.getData(), start), static_cast<std::size_t> (size)) != expected)
            break;

        juce::StringPairArray values (false);
        for (auto left = input.readInt(); left > 0; --left)
        {
            const auto key = input.readString();
            values.set (key, input.readString());
        }
        content.values = std::move (values);
        content.number = number;
        content.end = start + size;
        input.setPosition (content.end);
    }
    return content;
}
} // namespace

//==============================================================================
/** Adds records to the journal. Only one engine at a time has it open.

    A thread of its own does the writing: the operating system usually only copies the data, but it can also hold the
    caller until the disk answers, e.g. on Linux while another thread flushes a file, and on Windows while the drive is
    busy. In CI that took up to 0.2 s and 2.1 s (T-215). All functions are for the message thread. */
class SettingsFile::Journal final : private juce::Thread
{
public:
    explicit Journal (juce::File fileToUse)
        : juce::Thread ("Vibe settings journal")
        , file (std::move (fileToUse))
    {
    }

    ~Journal() override
    {
        close();
        {
            const std::scoped_lock lock (mutex);
            stopping = true;
        }
        changed.notify_all();
        stopThread (-1);
    }

    Journal (const Journal&) = delete;
    Journal& operator= (const Journal&) = delete;

    [[nodiscard]] const juce::File& getFile() const { return file; }
    [[nodiscard]] bool isOpen() const { return output != nullptr; }

    /** Of the last record; nothing if the journal is not open. */
    [[nodiscard]] std::optional<juce::int64> lastNumber() const
    {
        return isOpen() ? std::optional (number) : std::nullopt;
    }

    /** Fails if another engine has it open. */
    bool open()
    {
        close();
        if (lock())
        {
            // No buffer: a record goes to the operating system in one call.
            output = std::make_unique<juce::FileOutputStream> (file, 1);
            if (output->openedOk()) // on Windows not if another engine has it open
            {
                const auto content = readJournal (file);
                number = content.number;
                end = content.end;
                if (file.getSize() <= end || (output->setPosition (end) && output->truncate().wasOk()))
                    return true;
            }
        }
        close();
        return false;
    }

    void close()
    {
        waitUntilIdle();
        output.reset();
#if !JUCE_WINDOWS
        if (lockHandle >= 0)
            ::close (lockHandle);
        lockHandle = -1;
#endif
    }

    /** Starts to add a record. Wait for it before the next one, or the next one replaces it. */
    void append (const juce::StringPairArray& values)
    {
        if (!isOpen())
            return;
        ++number; // also if this fails: Settings.xml gets the number then
        submit ({values, number});
    }

    enum class Result
    {
        written,
        failed, ///< or the journal is not open
        pending,
    };
    /** The result of the last append(), `pending` if it takes longer than `limit`. */
    [[nodiscard]] Result waitForAppend (std::optional<std::chrono::milliseconds> limit)
    {
        if (!isOpen())
            return Result::failed;
        std::unique_lock lock (mutex);
        const auto idle = [this] { return isIdle(); };
        if (!limit)
            changed.wait (lock, idle);
        else if (!changed.wait_for (lock, *limit, idle))
            return Result::pending;
        return succeeded ? Result::written : Result::failed;
    }

    /** Settings.xml replaces all records up to `fileNumber`, which must include the last one. If the journal cannot be
        cleared or a power cut undoes it, the number in Settings.xml still tells that the records are old. */
    void clear (juce::int64 fileNumber)
    {
        jassert (fileNumber >= number);
        number = fileNumber;
        if (isOpen())
            submit ({std::nullopt, fileNumber});
    }

    void waitUntilIdle()
    {
        std::unique_lock lock (mutex);
        changed.wait (lock, [this] { return isIdle(); });
    }

    void deleteFile()
    {
        if (!isOpen())
            return;     // may be another engine's
        clear (number); // Windows may refuse to delete it
        waitUntilIdle();
        output.reset();
        file.deleteFile(); // before the lock is released
        close();
    }

    void setHook (std::function<void()> newHook)
    {
        const std::scoped_lock lock (mutex);
        hook = std::move (newHook);
    }

private:
    struct Job
    {
        std::optional<juce::StringPairArray> values; ///< nothing: clear the journal
        juce::int64 number = 0;
    };

    [[nodiscard]] bool isIdle() const { return !next && !writing; }

    /** A job replaces one that has not started: a newer record holds all settings, and only a journal whose last record
        is in Settings.xml is cleared. */
    void submit (Job job)
    {
        const std::unique_lock lock (mutex);
        // High priority: the message thread waits for it, and it has little to do.
        if (!isThreadRunning() && !startThread (juce::Thread::Priority::high))
        {
            succeeded = write (job); // no thread: write here
            return;
        }
        next = std::move (job);
        changed.notify_all();
    }

    void run() override
    {
        std::unique_lock lock (mutex);
        for (;;)
        {
            changed.wait (lock, [this] { return next || stopping; });
            if (!next)
                return;
            const auto job = std::move (*next);
            next.reset();
            writing = true;
            const auto beforeWrite = hook;
            lock.unlock();
            if (beforeWrite)
                beforeWrite();
            const auto ok = write (job);
            lock.lock();
            writing = false;
            succeeded = ok;
            // Not with the lock: if the woken message thread takes over the core of this one, it would wait for the
            // lock until this one gets a core again, longer than its limit (T-215).
            lock.unlock();
            changed.notify_all();
            lock.lock();
        }
    }

    [[nodiscard]] bool write (const Job& job)
    {
        if (!job.values)
        {
            // Only overwrites the first header, because truncating would wait for the disk.
            constexpr char nothing[headerSize] = {};
            if (end > 0 && output->setPosition (0))
                output->write (nothing, headerSize);
            end = 0;
            return true;
        }
        juce::MemoryOutputStream content;
        content.writeInt (job.values->size());
        for (int i = 0; i < job.values->size(); ++i)
        {
            content.writeString (job.values->getAllKeys()[i]);
            content.writeString (job.values->getAllValues()[i]);
        }
        juce::MemoryOutputStream record;
        record.writeInt (magicNumber);
        record.writeInt64 (job.number);
        record.writeInt64 (static_cast<juce::int64> (content.getDataSize()));
        record.writeInt64 (checksum (content.getData(), content.getDataSize()));
        record.write (content.getData(), content.getDataSize());

        // After a failed write, the next record replaces what it left.
        if (!output->setPosition (end) || !output->write (record.getData(), record.getDataSize()))
            return false;
        end += static_cast<juce::int64> (record.getDataSize());
        return true;
    }

    /** On Windows the open stream is the lock: nobody else can open the file for writing. */
    bool lock()
    {
#if !JUCE_WINDOWS
        const auto path = file.getFullPathName();
        for (int attempt = 0; attempt < 10; ++attempt)
        {
            lockHandle = ::open (path.toRawUTF8(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
            if (lockHandle < 0 || ::flock (lockHandle, LOCK_EX | LOCK_NB) != 0)
                return false;
            // The engine that had it may have deleted the file in between.
            struct stat locked = {};
            struct stat current = {};
            if (::fstat (lockHandle, &locked) == 0 && ::stat (path.toRawUTF8(), &current) == 0 &&
                locked.st_ino == current.st_ino && locked.st_dev == current.st_dev)
                return true;
            close();
        }
        return false;
#else
        return true;
#endif
    }

    const juce::File file;
    juce::int64 number = 0; ///< the highest one used so far

    // Used by the thread while it writes, otherwise by the message thread after waitUntilIdle().
    std::unique_ptr<juce::FileOutputStream> output; ///< null: not open
    juce::int64 end = 0;                            ///< of the last record in the file
#if !JUCE_WINDOWS
    int lockHandle = -1;
#endif

    std::mutex mutex;
    std::condition_variable changed;
    std::optional<Job> next;
    bool writing = false;
    bool succeeded = true;
    bool stopping = false;
    std::function<void()> hook;
};

//==============================================================================
/** The thread that writes Settings.xml. It takes over a copy of the settings, so the message thread never waits for a
    lock that is held during a write. */
class SettingsFile::Writer
{
public:
    Writer (juce::File fileToUse, juce::File journalFileToUse)
        : file (std::move (fileToUse))
        , journalFile (std::move (journalFileToUse))
    {
    }

    ~Writer()
    {
        {
            const std::scoped_lock lock (mutex);
            stopping = true;
        }
        changed.notify_all();
        if (thread.joinable())
            thread.join();
    }

    Writer (const Writer&) = delete;
    Writer& operator= (const Writer&) = delete;

    /** Has `values` written instead of any that are still waiting. `number` is that of their journal record, nothing
        if this engine does not have the journal. */
    void submit (juce::StringPairArray values, std::optional<juce::int64> number)
    {
        Job job{std::move (values), number};
        if (!thread.joinable())
        {
            try
            {
                thread = std::thread ([this] { run(); });
            }
            catch (const std::system_error&) // no thread: write here
            {
                const auto ok = write (job);
                const std::scoped_lock lock (mutex);
                succeeded = ok;
                writtenNumber = *job.number;
                return;
            }
        }
        {
            const std::scoped_lock lock (mutex);
            next = std::move (job);
        }
        changed.notify_all();
    }

    /** Waits until nothing is left to write. Returns the number in the file, nothing if the last write failed. */
    [[nodiscard]] std::optional<juce::int64> wait()
    {
        std::unique_lock lock (mutex);
        changed.wait (lock, [this] { return isIdle(); });
        return succeeded ? std::optional (writtenNumber) : std::nullopt;
    }

    enum class State
    {
        writing,
        written,
        failed,
    };
    [[nodiscard]] State state() const
    {
        const std::scoped_lock lock (mutex);
        if (!isIdle())
            return State::writing;
        return succeeded ? State::written : State::failed;
    }

    void setHook (std::function<void()> newHook)
    {
        const std::scoped_lock lock (mutex);
        hook = std::move (newHook);
    }

private:
    struct Job
    {
        juce::StringPairArray values;
        std::optional<juce::int64> number;
    };

    /** Without the journal, the file replaces what the other engine has stored so far. If that engine is still writing,
        its write must not come after this one: wait for it, but not for ever, because it may have been killed. */
    [[nodiscard]] bool write (Job& job) const
    {
        for (int attempt = 0; !job.number; ++attempt)
        {
            // The journal first: if the other engine clears it in between, the number is in the file already.
            const auto inJournal = readJournal (journalFile).number;
            const auto inFile = readFile (file).number;
            if (inJournal <= inFile || attempt == 50)
                job.number = std::max (inJournal, inFile);
            else
                juce::Thread::sleep (20);
        }
        return writeFile (file, job.values, *job.number);
    }

    [[nodiscard]] bool isIdle() const { return !next && !writing; }

    void run()
    {
        std::unique_lock lock (mutex);
        for (;;)
        {
            changed.wait (lock, [this] { return next || stopping; });
            if (!next)
                return;
            auto job = std::move (*next);
            next.reset();
            writing = true;
            const auto beforeWrite = hook;
            lock.unlock();
            if (beforeWrite)
                beforeWrite();
            const auto ok = write (job);
            lock.lock();
            writing = false;
            succeeded = ok;
            writtenNumber = *job.number;
            changed.notify_all();
        }
    }

    const juce::File file;
    const juce::File journalFile;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::optional<Job> next;
    bool writing = false;
    bool succeeded = true;
    juce::int64 writtenNumber = 0; ///< of the last job
    bool stopping = false;
    std::function<void()> hook;
    std::thread thread; ///< started by the first submit()
};

//==============================================================================
SettingsFile::SettingsFile (const juce::File& file)
    : juce::PropertiesFile (file, fileOptions())
    , journal (std::make_unique<Journal> (file.getSiblingFile (file.getFileName() + ".journal")))
    , writer (std::make_unique<Writer> (file, journal->getFile()))
{
    // Read again, with the number. The journal comes first, see Writer::write().
    journal->open();
    const auto stored = readJournal (journal->getFile());
    auto content = readFile (file);
    using State = FileContent::State;
    for (int i = 0; i < 10 && content.state == State::damaged; ++i) // on Windows perhaps being replaced right now
    {
        juce::Thread::sleep (20);
        content = readFile (file);
    }
    if (content.state != State::damaged)
        getAllProperties() = content.values;

    const auto isJournalNewer = content.state == State::ours ? stored.number > content.number // of a crashed engine
                                                             : content.state != State::foreign;
    if (stored.values && isJournalNewer)
    {
        getAllProperties() = *stored.values;
        if (journal->isOpen()) // otherwise another engine is about to write them
        {
            propertyChanged(); // starts the timer
            store (Wait::no);
        }
        return;
    }
    if (content.state == State::damaged)
        journal->close(); // the number is not known: the next store() waits for the file
    if (!journal->isOpen())
        return;
    const auto number = std::max (stored.number, content.number);
    journal->clear (number);
    journal->waitUntilIdle();
    if (content.state == State::foreign) // the journal needs a file with a number
    {
        writer->submit (getAllProperties(), number);
        if (!writer->wait())
            journal->close();
    }
}

SettingsFile::~SettingsFile()
{
    if (store (Wait::forFile) && writer->state() == Writer::State::written)
        journal->deleteFile();
    setNeedsToBeSaved (false); // the base class would try again, without checking that the file is complete
}

bool SettingsFile::store (Wait wait)
{
    if (!needsToBeSaved() && writer->state() != Writer::State::failed)
        return wait != Wait::forFile || writer->wait(); // written or being written

    juce::StringPairArray values;
    {
        const juce::ScopedLock lock (getLock());
        values = getAllProperties();
        setNeedsToBeSaved (false);
    }
    journal->append (values);
    // Before the writer starts: its flush would slow down the journal. A record that is still pending gets there as
    // soon as the disk answers, or Settings.xml with the same settings does.
    const auto isInJournal = journal->waitForAppend (wait == Wait::briefly ? std::optional (longestBriefWait)
                                                                           : std::nullopt) != Journal::Result::failed;
    writer->submit (std::move (values), journal->lastNumber());
    if (isInJournal && wait != Wait::forFile)
        return true;

    const auto fileNumber = writer->wait();
    if (!fileNumber)
    {
        if (!isInJournal)
            setNeedsToBeSaved (true);
        return isInJournal;
    }
    // The other engine may have quit, or a virus scanner may have held the journal: use it from now on. Not if it got
    // a newer record meanwhile.
    if (!journal->isOpen() && journal->open() && *journal->lastNumber() > *fileNumber)
        journal->close();
    if (journal->isOpen())
    {
        journal->clear (*fileNumber);
        journal->waitUntilIdle();
    }
    return true;
}

void SettingsFile::setWriteHookForTests (std::function<void()> hook)
{
    writer->setHook (std::move (hook));
}

void SettingsFile::setJournalHookForTests (std::function<void()> hook)
{
    journal->setHook (std::move (hook));
}

void SettingsFile::waitForJournalForTests()
{
    journal->waitUntilIdle();
}

void SettingsFile::timerCallback()
{
    // The base class starts the timer at a change and never stops it, because it does not save itself.
    const auto state = writer->state();
    if (needsToBeSaved())
        store (Wait::briefly); // nobody waits for an answer, so a stuck disk must not stop the message thread (T-215)
    else if (state == Writer::State::written)
    {
        if (const auto number = journal->lastNumber())
            journal->clear (*number);
    }
    else if (state == Writer::State::failed) // try again; the journal has the settings or gets them
    {
        const juce::ScopedLock lock (getLock());
        writer->submit (getAllProperties(), journal->lastNumber());
    }
}

bool storeSettings (tracktion::Engine& engine)
{
    auto& settings = engine.getPropertyStorage().getPropertiesFile();
    if (auto* file = dynamic_cast<SettingsFile*> (&settings))
        return file->store (SettingsFile::Wait::briefly);
    return settings.saveIfNeeded();
}
} // namespace vibe
