#include "vibe/SettingsFile.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

#if !JUCE_WINDOWS
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace vibe
{
namespace
{
constexpr int saveDelayMilliseconds = 2000;

juce::PropertiesFile::Options fileOptions()
{
    juce::PropertiesFile::Options options;
    options.millisecondsBeforeSaving = saveDelayMilliseconds; // starts the timer after a change
    options.storageFormat = juce::PropertiesFile::storeAsXML;
    return options;
}

/** Writes what juce::PropertiesFile writes and reads (PropertiesFile::saveAsXml), from a copy of the settings. */
bool writeFile (const juce::File& file, const juce::StringPairArray& values)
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
    return !file.isDirectory() && file.getParentDirectory().createDirectory() && document.writeTo (file, {});
}
} // namespace

//==============================================================================
/** The settings of each store() since Settings.xml was last up to date. A record is a header (magic number, record
    number, size and checksum of the content) and the settings. Records follow each other with rising numbers; what
    comes after the last one is left over from earlier use. */
class SettingsFile::Journal
{
public:
    explicit Journal (const juce::File& fileToUse)
        : file (fileToUse)
    {
        if (!lock())
            return;
        juce::MemoryBlock content;
        if (file.existsAsFile())
            file.loadFileAsData (content);
        // No buffer: a record goes to the operating system in one call.
        output = std::make_unique<juce::FileOutputStream> (file, 1);
        if (!output->openedOk()) // on Windows also if another engine has it open
        {
            output.reset();
            return;
        }
        read (content);
        if (static_cast<juce::int64> (content.getSize()) > end &&
            (!output->setPosition (end) || output->truncate().failed()))
            output.reset();
    }

    ~Journal()
    {
        output.reset();
#if !JUCE_WINDOWS
        if (lockHandle >= 0)
            ::close (lockHandle);
#endif
    }

    Journal (const Journal&) = delete;
    Journal& operator= (const Journal&) = delete;

    /** The settings an engine left here that did not quit cleanly. */
    [[nodiscard]] std::optional<juce::StringPairArray> takeRecovered() { return std::exchange (recovered, {}); }

    bool append (const juce::StringPairArray& values)
    {
        if (output == nullptr)
            return false;
        juce::MemoryOutputStream content;
        content.writeInt (values.size());
        for (int i = 0; i < values.size(); ++i)
        {
            content.writeString (values.getAllKeys()[i]);
            content.writeString (values.getAllValues()[i]);
        }
        juce::MemoryOutputStream record;
        record.writeInt (magicNumber);
        record.writeInt64 (number + 1);
        record.writeInt64 (static_cast<juce::int64> (content.getDataSize()));
        record.writeInt64 (checksum (content.getData(), content.getDataSize()));
        record.write (content.getData(), content.getDataSize());

        // After a failed write, the next record replaces what it left.
        if (!output->setPosition (end) || !output->write (record.getData(), record.getDataSize()))
            return false;
        ++number;
        end += static_cast<juce::int64> (record.getDataSize());
        return true;
    }

    /** Settings.xml is up to date. Only overwrites the first header, because truncating would wait for the disk. */
    void clear()
    {
        constexpr char nothing[headerSize] = {};
        if (output == nullptr || end == 0)
            return;
        if (output->setPosition (0))
            output->write (nothing, headerSize); // if this fails, the journal holds what is in Settings.xml
        end = 0;
    }

    void deleteFile()
    {
        if (output == nullptr)
            return; // may be another engine's
        output.reset();
        file.deleteFile();
    }

private:
    static constexpr int magicNumber = 0x4a534256; // "VBSJ"
    static constexpr std::size_t headerSize = 28;

    /** FNV-1a. */
    static juce::int64 checksum (const void* data, std::size_t size)
    {
        std::uint64_t hash = 14695981039346656037ull;
        for (std::size_t i = 0; i < size; ++i)
            hash = (hash ^ static_cast<const std::uint8_t*> (data)[i]) * 1099511628211ull;
        return static_cast<juce::int64> (hash);
    }

    /** One engine per journal. On Windows the open stream does that: nobody else can open the file for writing. */
    bool lock()
    {
#if !JUCE_WINDOWS
        lockHandle = ::open (file.getFullPathName().toRawUTF8(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        return lockHandle >= 0 && ::flock (lockHandle, LOCK_EX | LOCK_NB) == 0;
#else
        return true;
#endif
    }

    /** Finds the last complete record. */
    void read (const juce::MemoryBlock& data)
    {
        juce::MemoryInputStream input (data, false);
        while (input.getNumBytesRemaining() >= static_cast<juce::int64> (headerSize))
        {
            const auto magic = input.readInt();
            const auto recordNumber = input.readInt64();
            const auto size = input.readInt64();
            const auto expected = input.readInt64();
            const auto start = input.getPosition();
            if (magic != magicNumber || recordNumber <= number || size < 4 || size > input.getNumBytesRemaining() ||
                checksum (juce::addBytesToPointer (data.getData(), start), static_cast<std::size_t> (size)) != expected)
                return;

            juce::StringPairArray values (false);
            for (auto left = input.readInt(); left > 0; --left)
            {
                const auto key = input.readString();
                values.set (key, input.readString());
            }
            recovered = std::move (values);
            number = recordNumber;
            end = start + size;
            input.setPosition (end);
        }
    }

    const juce::File file;
    std::unique_ptr<juce::FileOutputStream> output; ///< null: no journal
    std::optional<juce::StringPairArray> recovered;
    juce::int64 number = 0; ///< of the last record
    juce::int64 end = 0;    ///< of the last record in the file
#if !JUCE_WINDOWS
    int lockHandle = -1;
#endif
};

//==============================================================================
/** The thread that writes Settings.xml. It takes over a copy of the settings, so the message thread never waits for a
    lock that is held during a write. */
class SettingsFile::Writer
{
public:
    explicit Writer (juce::File fileToUse)
        : file (std::move (fileToUse))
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

    /** Has `values` written instead of any that are still waiting. */
    void submit (juce::StringPairArray values)
    {
        if (!thread.joinable())
        {
            try
            {
                thread = std::thread ([this] { run(); });
            }
            catch (const std::system_error&) // no thread: write here
            {
                const auto ok = writeFile (file, values);
                const std::scoped_lock lock (mutex);
                succeeded = ok;
                return;
            }
        }
        {
            const std::scoped_lock lock (mutex);
            next = std::move (values);
        }
        changed.notify_all();
    }

    /** Waits until nothing is left to write; true if the last write succeeded. */
    [[nodiscard]] bool wait()
    {
        std::unique_lock lock (mutex);
        changed.wait (lock, [this] { return isIdle(); });
        return succeeded;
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
    [[nodiscard]] bool isIdle() const { return !next && !writing; }

    void run()
    {
        std::unique_lock lock (mutex);
        for (;;)
        {
            changed.wait (lock, [this] { return next || stopping; });
            if (!next)
                return;
            const auto values = std::move (*next);
            next.reset();
            writing = true;
            const auto beforeWrite = hook;
            lock.unlock();
            if (beforeWrite)
                beforeWrite();
            const auto ok = writeFile (file, values);
            lock.lock();
            writing = false;
            succeeded = ok;
            changed.notify_all();
        }
    }

    const juce::File file;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::optional<juce::StringPairArray> next;
    bool writing = false;
    bool succeeded = true;
    bool stopping = false;
    std::function<void()> hook;
    std::thread thread; ///< started by the first submit()
};

//==============================================================================
SettingsFile::SettingsFile (const juce::File& file)
    : juce::PropertiesFile (file, fileOptions())
    , journal (std::make_unique<Journal> (file.getSiblingFile (file.getFileName() + ".journal")))
    , writer (std::make_unique<Writer> (file))
{
    if (const auto recovered = journal->takeRecovered())
    {
        getAllProperties() = *recovered;
        setNeedsToBeSaved (true);
        store (Wait::no);
    }
}

SettingsFile::~SettingsFile()
{
    if (store (Wait::forFile) && writer->state() == Writer::State::written)
        journal->deleteFile();
}

bool SettingsFile::store (Wait wait)
{
    if (!needsToBeSaved() && writer->state() != Writer::State::failed)
        return wait == Wait::no || writer->wait(); // written or being written

    juce::StringPairArray values;
    {
        const juce::ScopedLock lock (getLock());
        values = getAllProperties();
        setNeedsToBeSaved (false);
    }
    const auto isInJournal = journal->append (values);
    writer->submit (std::move (values));
    if (isInJournal && wait == Wait::no)
        return true;

    const auto isInFile = writer->wait();
    if (isInFile)
        journal->clear();
    else if (!isInJournal)
        setNeedsToBeSaved (true);
    return isInFile || isInJournal;
}

void SettingsFile::setWriteHookForTests (std::function<void()> hook)
{
    writer->setHook (std::move (hook));
}

void SettingsFile::timerCallback()
{
    // The base class starts the timer at a change and never stops it, because it does not save itself.
    const auto state = writer->state();
    if (needsToBeSaved())
        store (Wait::no);
    else if (state == Writer::State::written)
        journal->clear();
    else if (state == Writer::State::failed) // try again; the settings are in the journal already
        writer->submit (getAllProperties());
}

bool storeSettings (tracktion::Engine& engine)
{
    auto& settings = engine.getPropertyStorage().getPropertiesFile();
    if (auto* file = dynamic_cast<SettingsFile*> (&settings))
        return file->store (SettingsFile::Wait::no);
    return settings.saveIfNeeded();
}
} // namespace vibe
