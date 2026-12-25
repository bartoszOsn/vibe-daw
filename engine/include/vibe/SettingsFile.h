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
    next start takes them from there. The operating system usually takes them at once, but it can make the caller wait
    for a busy disk, so another thread does it, and Wait::briefly does not wait longer than 20 ms (T-215): only if the
    engine is killed while the disk is stuck, the last change can be lost. A clean quit writes everything and deletes
   the journal. (After a power cut, changes of the last seconds may be missing, but an older journal never replaces a
   newer Settings.xml.)

    Settings.xml holds the number of the last journal record that it replaces. Only a later record is used at the
    start. A file without a valid number was written by an older build or by hand; it always wins over the journal.
    (An older build reads the file as usual and drops the number.)

    One thread does all writes and always writes the newest settings, so an older state never replaces a newer one.

    Without a journal (another engine uses the same folder, or it cannot be written), store() waits for the file, and
    then tries to open the journal for the next time. If two engines change settings at the same time, the one that
    stores last wins with all of its settings, as with any juce::PropertiesFile.

    Changes that nobody stores are written about 2 s later. Message thread only.
*/
class SettingsFile final : public juce::PropertiesFile
{
public:
    explicit SettingsFile (const juce::File& file);
    ~SettingsFile() override;

    enum class Wait
    {
        briefly, ///< as `no`, but return after 20 ms if the disk is stuck; the changes follow when it answers
        no,      ///< return as soon as a crash cannot lose the changes
        forFile, ///< return when Settings.xml is written
    };
    /** Stores all changes. False: they are neither in the file nor in the journal. */
    bool store (Wait wait);

    /** Tests only: called on the writer thread before each write. */
    void setWriteHookForTests (std::function<void()> hook);
    /** Tests only: called on the journal's thread before each write to the journal. */
    void setJournalHookForTests (std::function<void()> hook);
    /** Tests only: returns when the disk has answered and nothing is left to write to the journal. */
    void waitForJournalForTests();

private:
    void timerCallback() override;

    class Journal;
    class Writer;
    std::unique_ptr<Journal> journal;
    std::unique_ptr<Writer> writer;
};

/** Stores the engine's settings without waiting for the disk (SettingsFile::Wait::briefly). False: not stored. */
[[nodiscard]] bool storeSettings (tracktion::Engine& engine);
} // namespace vibe
