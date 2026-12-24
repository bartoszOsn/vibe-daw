// T-148: the engine settings file, written by a background thread with a journal for crashes (vibe::SettingsFile).

#include "support/TestEngine.h"
#include "vibe/SettingsFile.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <future>
#include <memory>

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
