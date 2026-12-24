#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <functional>
#include <memory>

namespace vibe
{
/**
    The engine's settings file (Settings.xml), as Tracktion's property storage uses it, but written by a background
    thread (T-148). Writing it takes a new file, a flush to the disk and a rename; on Windows a virus scanner that
    holds one of the files makes JUCE wait 100 ms and more between its attempts, too long for the message thread.

    No change is lost meanwhile: every store() first adds the settings to a journal file that is already open
    (Settings.xml.journal). That only hands them to the operating system, which keeps them if the engine is killed. The
    next start takes them from there. A clean quit writes everything and deletes the journal. (After a power cut,
    changes whose write to Settings.xml had not finished may be missing.)

    One thread does all writes and always writes the newest settings, so an older state never replaces a newer one.

    Without a journal (another engine uses the same folder, or it cannot be written), store() waits for the file.

    Changes that nobody stores are written about 2 s later. Message thread only.
*/
class SettingsFile final : public juce::PropertiesFile
{
public:
    explicit SettingsFile (const juce::File& file);
    ~SettingsFile() override;

    enum class Wait
    {
        no,      ///< return as soon as a crash cannot lose the changes
        forFile, ///< return when Settings.xml is written
    };
    /** Stores all changes. False: they are neither in the file nor in the journal. */
    bool store (Wait wait);

    /** Tests only: called on the writer thread before each write. */
    void setWriteHookForTests (std::function<void()> hook);

private:
    void timerCallback() override;

    class Journal;
    class Writer;
    std::unique_ptr<Journal> journal;
    std::unique_ptr<Writer> writer;
};

/** Stores the engine's settings without waiting for the disk (SettingsFile::Wait::no). False: not stored. */
[[nodiscard]] bool storeSettings (tracktion::Engine& engine);
} // namespace vibe
