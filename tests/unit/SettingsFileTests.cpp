// T-148: the engine settings file, written by a background thread with a journal for crashes (vibe::SettingsFile).

#include "support/TestEngine.h"
#include "vibe/SettingsFile.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#if !JUCE_WINDOWS
#include <csignal>
#include <sys/resource.h>
#endif

using vibe::SettingsFile;
using vibe::test::TempDir;
using Wait = vibe::SettingsFile::Wait;

namespace
{
/** The value of `key` in Settings.xml, read like Tracktion's own property storage does. */
juce::String valueInFile (const juce::File& file, const juce::String& key)
{
    juce::PropertiesFile::Options options;
    options.doNotSave = true;
    return juce::PropertiesFile (file, options).getValue (key);
}

/** Changes the settings like a build from before T-148, which does not know the journal. */
void changeWithOldBuild (const juce::File& file, const juce::String& key, const juce::String& value)
{
    juce::PropertiesFile::Options options;
    options.storageFormat = juce::PropertiesFile::storeAsXML;
    options.millisecondsBeforeSaving = -1;
    juce::PropertiesFile settings (file, options);
    settings.setValue (key, value);
    REQUIRE (settings.save());
}

juce::MemoryBlock contentOf (const juce::File& file)
{
    juce::MemoryBlock content;
    if (file.existsAsFile())
        REQUIRE (file.loadFileAsData (content));
    return content;
}

/** A settings folder that can be copied as it is now: what is left if every engine that uses it is killed. */
struct SettingsFolder
{
    TempDir folder;
    juce::File file = folder.file ("Settings.xml");
    juce::File journal = folder.file ("Settings.xml.journal");

    [[nodiscard]] std::unique_ptr<SettingsFolder> killed() const
    {
        auto copy = std::make_unique<SettingsFolder>();
        for (const auto& [from, to] : {std::pair (file, copy->file), std::pair (journal, copy->journal)})
            if (const auto content = contentOf (from); from.existsAsFile())
                REQUIRE (to.replaceWithData (content.getData(), content.getSize()));
        return copy;
    }

    /** What the next engine reads. */
    [[nodiscard]] juce::String value (const juce::String& key = "key") const
    {
        return SettingsFile (file).getValue (key, "none");
    }
};

/** Holds the writes of `settings` until it is destroyed (which must be before `settings`). */
class HeldWrites final
{
public:
    explicit HeldWrites (SettingsFile& settingsToUse)
        : settings (settingsToUse)
    {
        settings.setWriteHookForTests ([released = finish.get_future().share()]
                                       { (void)released.wait_for (std::chrono::seconds (10)); });
    }
    ~HeldWrites()
    {
        settings.setWriteHookForTests ({});
        finish.set_value();
    }
    HeldWrites (const HeldWrites&) = delete;
    HeldWrites& operator= (const HeldWrites&) = delete;

private:
    SettingsFile& settings;
    std::promise<void> finish;
};

/** Changes "key". */
void change (SettingsFile& settings, const juce::String& value, Wait wait = Wait::no)
{
    settings.setValue ("key", value);
    REQUIRE (settings.store (wait));
}

/** Waits until Settings.xml has `value`. */
bool waitForValue (const juce::File& file, const juce::String& value)
{
    for (int i = 0; i < 500 && valueInFile (file, "key") != value; ++i)
        juce::Thread::sleep (10);
    return valueInFile (file, "key") == value;
}
} // namespace

TEST_CASE ("T-148 settings keep text, XML and Unicode values across a restart", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir folder;
    const auto file = folder.file ("Settings.xml");
    const auto text = juce::String::fromUTF8 ("\xc5\xbb\xc3\xb3\xc5\x82w <&\"'> ");
    juce::XmlElement xml ("LIST");
    xml.createNewChildElement ("ITEM")->setAttribute ("path", text);
    {
        SettingsFile settings (file);
        settings.setValue ("text", text);
        settings.setValue ("xml", &xml);
        CHECK (settings.store (Wait::forFile));
        CHECK (valueInFile (file, "text") == text);
    }
    SettingsFile settings (file);
    CHECK (settings.getValue ("text") == text);
    const auto read = settings.getXmlValue ("xml");
    REQUIRE (read != nullptr);
    CHECK (read->isEquivalentTo (&xml, false));
}

TEST_CASE ("T-148 a change that nobody stores is written by itself after a while and when quitting", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir folder;
    const auto file = folder.file ("Settings.xml");
    {
        SettingsFile settings (file);
        settings.setValue ("key", "one");
        for (int i = 0; i < 100 && valueInFile (file, "key") != "one"; ++i)
            vibe::test::pumpMessageLoop (100);
        CHECK (valueInFile (file, "key") == "one");
        settings.setValue ("key", "two");
    }
    CHECK (valueInFile (file, "key") == "two");
}

TEST_CASE ("T-148 after a crash the last complete record of the journal is used", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir folder;
    juce::MemoryBlock oneRecord;
    juce::MemoryBlock twoRecords;
    {
        std::promise<void> finishWrites;
        SettingsFile settings (folder.file ("Settings.xml"));
        settings.setWriteHookForTests ([released = finishWrites.get_future().share()]
                                       { (void)released.wait_for (std::chrono::seconds (10)); });
        const auto journal = folder.file ("Settings.xml.journal");
        settings.setValue ("key", "one");
        REQUIRE (settings.store (Wait::no));
        REQUIRE (journal.loadFileAsData (oneRecord));
        settings.setValue ("key", "two");
        REQUIRE (settings.store (Wait::no));
        REQUIRE (journal.loadFileAsData (twoRecords));
        finishWrites.set_value();
    }
    REQUIRE (twoRecords.getSize() > oneRecord.getSize());

    // Killed after `size` bytes of the journal were written.
    const auto valueAfterCrash = [&] (std::size_t size)
    {
        const TempDir crashed;
        REQUIRE (crashed.file ("Settings.xml.journal").replaceWithData (twoRecords.getData(), size));
        return SettingsFile (crashed.file ("Settings.xml")).getValue ("key", "none");
    };
    CHECK (valueAfterCrash (twoRecords.getSize()) == "two");
    CHECK (valueAfterCrash (twoRecords.getSize() - 1) == "one");
    CHECK (valueAfterCrash (oneRecord.getSize() + 10) == "one");
    CHECK (valueAfterCrash (oneRecord.getSize()) == "one");
    CHECK (valueAfterCrash (oneRecord.getSize() - 1) == "none");
    CHECK (valueAfterCrash (0) == "none");
}

TEST_CASE ("T-148 a journal whose settings are in the file is not used again", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir folder;
    const TempDir crashed;
    {
        SettingsFile settings (folder.file ("Settings.xml"));
        for (const auto* value : {"one", "two"})
        {
            settings.setValue ("key", value);
            REQUIRE (settings.store (Wait::forFile));
        }
        juce::MemoryBlock journal;
        REQUIRE (folder.file ("Settings.xml.journal").loadFileAsData (journal));
        REQUIRE (journal.getSize() > 0);
        REQUIRE (crashed.file ("Settings.xml.journal").replaceWithData (journal.getData(), journal.getSize()));
    }
    CHECK (SettingsFile (crashed.file ("Settings.xml")).getValue ("key", "none") == "none");
}

TEST_CASE ("T-148 a second engine on the same settings folder writes the file before store() returns", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const TempDir folder;
    const auto file = folder.file ("Settings.xml");
    SettingsFile first (file);
    {
        SettingsFile second (file);
        second.setValue ("key", "second");
        CHECK (second.store (Wait::no));
        CHECK (valueInFile (file, "key") == "second");
    }
    CHECK (folder.file ("Settings.xml.journal").exists()); // the first one's
}

// Finding 12 (a).
TEST_CASE ("T-148 a journal never replaces settings that an older build or a user wrote after it", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const SettingsFolder folder;
    SettingsFile settings (folder.file);
    change (settings, "one", Wait::forFile);

    SECTION ("the file has the last change, the journal is not cleared yet")
    {
        change (settings, "two");
        REQUIRE (waitForValue (folder.file, "two"));
    }
    SECTION ("the last change is only in the journal")
    {
        const HeldWrites held (settings);
        change (settings, "two");
        CHECK (folder.killed()->value() == "two");
        const auto killed = folder.killed();
        changeWithOldBuild (killed->file, "key", "old build");
        CHECK (killed->value() == "old build");
        CHECK (killed->value() == "old build"); // and stays
        return;
    }

    const auto killed = folder.killed();
    CHECK (killed->value() == "two");

    // Also if the older build restores a state that the journal knows.
    for (const auto* value : {"old build", "one", "two"})
    {
        const auto downgraded = folder.killed();
        changeWithOldBuild (downgraded->file, "key", value);
        changeWithOldBuild (downgraded->file, "other", "old build");
        CHECK (downgraded->value() == value);
        CHECK (downgraded->value ("other") == "old build");
    }

    const auto edited = folder.killed();
    REQUIRE (edited->file.replaceWithText (edited->file.loadFileAsString().replace ("two", "by hand")));
    CHECK (edited->value() == "by hand");
}

TEST_CASE ("T-148 a crash after an update from an older build keeps the changes", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const SettingsFolder folder;
    changeWithOldBuild (folder.file, "key", "old build");
    changeWithOldBuild (folder.file, "other", "old build");
    SettingsFile settings (folder.file);
    CHECK (settings.getValue ("key") == "old build");

    const HeldWrites held (settings);
    change (settings, "new build");
    REQUIRE (valueInFile (folder.file, "key") == "old build");
    const auto killed = folder.killed();
    CHECK (killed->value() == "new build");
    CHECK (killed->value ("other") == "old build");
}

// Finding 12 (b).
TEST_CASE ("T-148 with two engines on one folder a crash keeps what was stored last", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const SettingsFolder folder;
    SettingsFile first (folder.file);
    SettingsFile second (folder.file);

    SECTION ("the second one stores last")
    {
        change (first, "first", Wait::no);
        REQUIRE (waitForValue (folder.file, "first")); // but the journal still has it
        change (second, "second");
        CHECK (folder.killed()->value() == "second");
    }
    SECTION ("the second one stores a state that the journal has too")
    {
        change (first, "same");
        change (first, "first");
        REQUIRE (waitForValue (folder.file, "first"));
        change (second, "same");
        CHECK (folder.killed()->value() == "same");
    }
    SECTION ("the first one stores last and is killed before the file is written")
    {
        change (first, "first", Wait::forFile);
        change (second, "second");
        const HeldWrites held (first);
        change (first, "first again");
        REQUIRE (valueInFile (folder.file, "key") == "second");
        CHECK (folder.killed()->value() == "first again");
    }
    SECTION ("the second one stores while the first one still writes")
    {
        first.setWriteHookForTests ([] { juce::Thread::sleep (300); });
        change (first, "first");
        change (second, "second");
        CHECK (first.store (Wait::forFile)); // nothing left to write
        CHECK (valueInFile (folder.file, "key") == "second");
        CHECK (folder.killed()->value() == "second");
    }
    SECTION ("the second one stores while a change of the first one is only in the journal")
    {
        const HeldWrites held (first);
        change (first, "first");
        change (second, "second");
        CHECK (folder.killed()->value() == "second");
    }
}

TEST_CASE ("T-148 an engine that starts while another one still writes gets the newest settings", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const SettingsFolder folder;
    SettingsFile first (folder.file);
    change (first, "one", Wait::forFile);
    const HeldWrites held (first);
    change (first, "two");
    REQUIRE (valueInFile (folder.file, "key") == "one");
    CHECK (folder.value() == "two");
}

// Finding 12 (c): the file reached the disk, the clearing of the journal did not.
TEST_CASE ("T-148 an old journal that returns after a power cut is not used", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const SettingsFolder folder;
    juce::MemoryBlock oldJournal;
    {
        SettingsFile settings (folder.file);
        change (settings, "one", Wait::forFile);
        {
            const HeldWrites held (settings);
            change (settings, "two");
            oldJournal = contentOf (folder.journal);
        }
        REQUIRE (settings.store (Wait::forFile));
        change (settings, "one", Wait::forFile); // the state the old journal started from
    }
    REQUIRE (folder.journal.replaceWithData (oldJournal.getData(), oldJournal.getSize()));
    CHECK (folder.value() == "one");
}

TEST_CASE ("T-148 after a recovery the journal is cleared without another change", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const SettingsFolder folder;
    std::unique_ptr<SettingsFolder> killed;
    {
        SettingsFile settings (folder.file);
        const HeldWrites held (settings);
        change (settings, "one");
        killed = folder.killed();
    }
    const SettingsFile settings (killed->file);
    CHECK (settings.getValue ("key") == "one");
    const auto isCleared = [&]
    {
        const auto content = contentOf (killed->journal);
        return content.getSize() > 0 && content[0] == 0;
    };
    for (int i = 0; i < 100 && !isCleared(); ++i)
        vibe::test::pumpMessageLoop (100);
    CHECK (isCleared());
    CHECK (valueInFile (killed->file, "key") == "one");
}

// Finding 15.
TEST_CASE ("T-148 an engine without the journal uses it as soon as it is free", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const SettingsFolder folder;
    auto first = std::make_unique<SettingsFile> (folder.file);
    SettingsFile second (folder.file);
    change (*first, "first");
    SECTION ("the other engine has quit")
    {
        first.reset();
    }
    SECTION ("the other engine is still there")
    {
        change (second, "second");
        CHECK (valueInFile (folder.file, "key") == "second");
        first.reset();
    }
    change (second, "waits"); // opens the journal
    CHECK (valueInFile (folder.file, "key") == "waits");

    const HeldWrites held (second);
    change (second, "journal");
    CHECK (valueInFile (folder.file, "key") == "waits");
    CHECK (folder.killed()->value() == "journal");
}

#if !JUCE_WINDOWS
namespace
{
/** Makes a write beyond `size` bytes of a file stop there, as on a full disk: write() returns less, and an error the
    next time. (Windows either writes everything or reports an error.) */
class FileSizeLimit final
{
public:
    explicit FileSizeLimit (rlim_t size)
    {
        REQUIRE (::getrlimit (RLIMIT_FSIZE, &before) == 0);
        auto limited = before;
        limited.rlim_cur = size;
        REQUIRE (::setrlimit (RLIMIT_FSIZE, &limited) == 0);
    }
    ~FileSizeLimit()
    {
        ::setrlimit (RLIMIT_FSIZE, &before);
        std::signal (SIGXFSZ, handlerBefore);
    }
    FileSizeLimit (const FileSizeLimit&) = delete;
    FileSizeLimit& operator= (const FileSizeLimit&) = delete;

private:
    void (*handlerBefore) (int) = std::signal (SIGXFSZ, SIG_IGN);
    rlimit before = {};
};
} // namespace

// Finding 13.
TEST_CASE ("T-148 a write that stops halfway on a full disk never replaces the settings", "[settings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const SettingsFolder folder;
    // Takes 5 times as much space in the XML file as in the journal. The larger size does not fit into the buffer of
    // juce::FileOutputStream.
    const auto size = GENERATE (3000, 30000);
    const auto big = juce::String::repeatedString ("&", size);
    auto settings = std::make_unique<SettingsFile> (folder.file);
    change (*settings, "one", Wait::forFile);
    const auto before = contentOf (folder.file);

    SECTION ("the journal still has space")
    {
        {
            const FileSizeLimit limit (static_cast<rlim_t> (size) * 2);
            settings->setValue ("key", big);
            CHECK (settings->store (Wait::forFile)); // in the journal
            CHECK (contentOf (folder.file) == before);
            vibe::test::pumpMessageLoop (2500); // the timer must not clear the journal
            CHECK (contentOf (folder.file) == before);
            CHECK (folder.folder.path().getNumberOfChildFiles (juce::File::findFiles) == 2); // no temporary file
        }
        CHECK (folder.killed()->value() == big);
        for (int i = 0; i < 100 && valueInFile (folder.file, "key") != big; ++i)
            vibe::test::pumpMessageLoop (100);
        CHECK (valueInFile (folder.file, "key") == big); // tried again
    }
    SECTION ("there is no space at all")
    {
        {
            const FileSizeLimit limit (static_cast<rlim_t> (size) / 2);
            settings->setValue ("key", big);
            CHECK_FALSE (settings->store (Wait::no));
            CHECK (contentOf (folder.file) == before);
            settings.reset(); // quits
            CHECK (contentOf (folder.file) == before);
        }
        CHECK (folder.value() == "one");
    }
}
#endif
