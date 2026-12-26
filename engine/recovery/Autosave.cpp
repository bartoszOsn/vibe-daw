#include "vibe/recovery/Autosave.h"

#include "vibe/Paths.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Recording.h"
#include "vibe/versioning/ProjectVersions.h"

#include <juce_cryptography/juce_cryptography.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <set>
#include <system_error>
#include <utility>

namespace vibe::recovery
{
namespace
{
constexpr int minIntervalSeconds = 1;
constexpr int maxIntervalSeconds = 3600;
constexpr int maxAfterCommands = 10000;

juce::String lockName (const std::string& id)
{
    return "VibeDAW-recovery-" + juce::String (id);
}

/** Writes `file` through a temporary file in the same folder that is flushed to disk (fsync / FlushFileBuffers)
    before it replaces `file`, so a crash or power loss leaves either the old or the complete new file. */
template <typename WriteBody>
bool writeAtomically (const juce::File& file, WriteBody&& writeBody)
{
    juce::TemporaryFile temp (file, juce::TemporaryFile::useHiddenFile);
    {
        juce::FileOutputStream out (temp.getFile());
        if (!out.openedOk() || !writeBody (out))
            return false;
        out.flush();
        if (out.getStatus().failed())
            return false;
    }
    return temp.overwriteTargetFileWithTemporary();
}

bool writeTextAtomically (const juce::File& file, const std::string& text)
{
    return writeAtomically (file, [&text] (juce::OutputStream& out) { return out.write (text.data(), text.size()); });
}

bool writeXmlAtomically (const juce::File& file, const juce::XmlElement& xml)
{
    return writeAtomically (file,
                            [&xml] (juce::OutputStream& out)
                            {
                                xml.writeTo (out);
                                return true;
                            });
}

/** Lower-case hex SHA-256 of the project file in `projectFolder`, or nothing if it cannot be read completely. */
std::optional<std::string> projectFileHash (const juce::File& projectFolder)
{
    const auto file = projectFolder.getChildFile (model::projectFiles::editFileName);
    juce::FileInputStream stream (file);
    if (!stream.openedOk())
        return std::nullopt;
    const juce::SHA256 hash (stream);
    if (stream.getPosition() != file.getSize())
        return std::nullopt; // read error
    return hash.toHexString().toStdString();
}

std::filesystem::path toPath (const juce::File& file)
{
#if JUCE_WINDOWS
    return std::filesystem::path (file.getFullPathName().toWideCharPointer());
#else
    return std::filesystem::path (file.getFullPathName().toStdString());
#endif
}

/** Copies `source` to `target` atomically and flushed to disk (writeAtomically). */
bool copyDurably (const juce::File& source, const juce::File& target)
{
    juce::FileInputStream in (source);
    if (!in.openedOk())
        return false;
    const auto size = source.getSize();
    return writeAtomically (target, [&in, size] (juce::OutputStream& out)
                            { return out.writeFromInputStream (in, -1) == size; });
}

/** Store file names (`<sha256>.<ext>`) of every `audio/<store file>` property value in `tree` (audio clip sources,
    sampler sounds, whatever else refers to the project's audio store). */
void collectStoreReferences (const juce::ValueTree& tree, std::set<juce::String>& names)
{
    const juce::String prefix = juce::String (model::projectFiles::audioFolderName) + "/";
    for (int i = 0; i < tree.getNumProperties(); ++i)
    {
        const auto& value = tree.getProperty (tree.getPropertyName (i));
        if (!value.isString())
            continue;
        const auto text = value.toString();
        if (text.startsWith (prefix) && model::isStoreFileName (text.substring (prefix.length())))
            names.insert (text.substring (prefix.length()));
    }
    for (const auto& child : tree)
        collectStoreReferences (child, names);
}

juce::Time abandonedBefore()
{
    return juce::Time::getCurrentTime() - juce::RelativeTime::days (abandonedAfterDays);
}

std::optional<nlohmann::json> readJsonObject (const juce::File& file)
{
    if (!file.existsAsFile())
        return std::nullopt;
    auto json = nlohmann::json::parse (file.loadFileAsString().toStdString(), nullptr, /*allow_exceptions*/ false);
    if (json.is_discarded() || !json.is_object())
        return std::nullopt;
    return json;
}

std::optional<std::string> stringField (const nlohmann::json& json, const char* key)
{
    const auto it = json.find (key);
    if (it == json.end() || !it->is_string())
        return std::nullopt;
    return it->get<std::string>();
}

/** `<project>.vibe/recovery/<id>.tracktionedit` */
juce::File projectCopyFor (const juce::File& projectFolder, const std::string& id)
{
    return projectFolder.getChildFile (recoveryFiles::projectFolderName)
        .getChildFile (juce::String (id) + recoveryFiles::editFileExtension);
}

/** Deletes a recovery copy; also its folder when that is a project's recovery/ folder left empty. */
void deleteCopy (const juce::File& editFile, const juce::File& entryFolder)
{
    if (editFile == juce::File{})
        return;
    editFile.deleteFile();
    const auto parent = editFile.getParentDirectory();
    if (parent != entryFolder && parent.getFileName() == recoveryFiles::projectFolderName && parent.isDirectory() &&
        parent.getNumberOfChildFiles (juce::File::findFilesAndDirectories, "*") == 0)
        parent.deleteFile();
}

/** Takes the session lock of `id` without waiting; nullptr if another process (or object) holds it. */
std::unique_ptr<juce::InterProcessLock> takeLock (const std::string& id)
{
    auto lock = std::make_unique<juce::InterProcessLock> (lockName (id));
    if (!lock->enter (0))
        return nullptr;
    return lock;
}

/** Releases a lock taken with takeLock and deletes its lock file. */
void releaseLock (std::unique_ptr<juce::InterProcessLock>& lock, const std::string& id)
{
    if (lock == nullptr)
        return;
    lock.reset();
    vibe::deleteLockFile (lockName (id));
}

int intField (const nlohmann::json& json, const char* key, int fallback, int minimum, int maximum)
{
    const auto it = json.find (key);
    if (it == json.end() || !it->is_number_integer())
        return fallback;
    const auto value = it->get<std::int64_t>();
    return value < minimum || value > maximum ? fallback : static_cast<int> (value);
}

/** T-108: the folder `folder` resolves to (symbolic links and `..` resolved), or nothing if it does not exist. */
std::optional<std::filesystem::path> canonicalFolder (const juce::File& folder)
{
    std::error_code error;
    auto path = std::filesystem::canonical (toPath (folder), error);
    if (error || !std::filesystem::is_directory (path, error) || error)
        return std::nullopt;
    return path;
}

/** T-108: true if a takes.json path `file` may name a partial take of an entry of `projectFolder` (see the class
    comment): an existing regular file (no symbolic link) named like a recording in progress, directly in
    `<projectFolder>/audio` or in `<temporary directory>/vibe-unsaved-<...>/audio`, compared
    after resolving symbolic links. */
bool isPartialTakePath (const juce::File& file, const std::optional<juce::File>& projectFolder)
{
    if (!model::isRecordingFile (file) || file.isSymbolicLink() || !file.existsAsFile())
        return false;
    std::error_code error;
    if (std::filesystem::is_symlink (std::filesystem::symlink_status (toPath (file), error)) || error)
        return false;
    const auto parent = canonicalFolder (file.getParentDirectory());
    if (!parent)
        return false;
    if (projectFolder)
        if (const auto audio = canonicalFolder (projectFolder->getChildFile (model::projectFiles::audioFolderName));
            audio && *audio == *parent)
            return true;
    // A never-saved project's staging folder (model::Project), also for a project saved during the take.
    const auto staging = parent->parent_path();
    const auto temporary = canonicalFolder (vibe::temporaryDirectory());
    return temporary && parent->filename() == model::projectFiles::audioFolderName &&
           staging.filename().string().starts_with ("vibe-unsaved-") && staging.parent_path() == *temporary;
}

/** T-108: true if `path` has a `.` or `..` component (juce::File would resolve it; takes.json never has one). */
bool hasDotComponent (const std::string& path)
{
    const auto parts =
        juce::StringArray::fromTokens (juce::String::fromUTF8 (path.c_str()).replaceCharacter ('\\', '/'), "/", "");
    return parts.contains (".") || parts.contains ("..");
}

/** T-108: the takes of `takes.json` in `entryFolder` whose files are partial recordings that still exist in an
    allowed folder (isPartialTakePath; nothing if there is no such file or it is unreadable). */
std::vector<PartialTake> readPartialTakes (const juce::File& entryFolder,
                                           const std::optional<juce::File>& projectFolder)
{
    std::vector<PartialTake> takes;
    const auto json = readJsonObject (entryFolder.getChildFile (recoveryFiles::takesFileName));
    if (!json || stringField (*json, "format") != recoveryFiles::takesFormatName)
        return takes;
    const auto list = json->find ("takes");
    if (list == json->end() || !list->is_array())
        return takes;
    for (const auto& item : *list)
    {
        if (!item.is_object())
            continue;
        const auto trackId = stringField (item, "trackId");
        const auto path = stringField (item, "file");
        const auto start = item.find ("startSeconds");
        const auto beat = item.find ("startBeat");
        if (!trackId || !path || start == item.end() || !start->is_number() || beat == item.end() ||
            !beat->is_number() || !juce::File::isAbsolutePath (juce::String::fromUTF8 (path->c_str())) ||
            hasDotComponent (*path))
            continue;
        const juce::File file (juce::String::fromUTF8 (path->c_str()));
        // Only recordings in progress of this entry's project: takes.json can never make recovery touch another file.
        if (!isPartialTakePath (file, projectFolder))
            continue;
        PartialTake take;
        take.trackId = *trackId;
        take.trackName = stringField (item, "trackName").value_or ("");
        take.startSeconds = std::max (0.0, start->get<double>());
        take.startBeat = std::max (0.0, beat->get<double>());
        take.file = file;
        take.lengthSeconds = model::partialRecordingSeconds (file);
        takes.push_back (std::move (take));
    }
    return takes;
}

std::string takesJson (const std::vector<PartialTake>& takes)
{
    auto list = nlohmann::json::array();
    for (const auto& take : takes)
        list.push_back ({{"trackId", take.trackId},
                         {"trackName", take.trackName},
                         {"startSeconds", take.startSeconds},
                         {"startBeat", take.startBeat},
                         {"file", take.file.getFullPathName().toStdString()}});
    const nlohmann::json json{{"format", recoveryFiles::takesFormatName},
                              {"formatVersion", recoveryFiles::takesFormatVersion},
                              {"takes", std::move (list)}};
    return json.dump (2) + "\n";
}

AutosaveSettings settingsFromJson (const nlohmann::json& json)
{
    AutosaveSettings settings;
    const auto autosave = json.find ("autosave");
    if (autosave == json.end() || !autosave->is_object())
        return settings;
    if (const auto enabled = autosave->find ("enabled"); enabled != autosave->end() && enabled->is_boolean())
        settings.enabled = enabled->get<bool>();
    settings.intervalSeconds =
        intField (*autosave, "intervalSeconds", defaultIntervalSeconds, minIntervalSeconds, maxIntervalSeconds);
    settings.afterCommands = intField (*autosave, "afterCommands", defaultAfterCommands, 0, maxAfterCommands);
    return settings;
}
} // namespace

juce::File defaultRecoveryParent (const juce::File& prefsFolder, bool customSettingsFolder)
{
#if JUCE_WINDOWS
    if (!customSettingsFolder)
    {
        const auto fromEnvironment = juce::SystemStats::getEnvironmentVariable ("LOCALAPPDATA", {});
        const auto local = fromEnvironment.isNotEmpty() && juce::File::isAbsolutePath (fromEnvironment)
                               ? juce::File (fromEnvironment)
                               : juce::File::getSpecialLocation (juce::File::windowsLocalAppData);
        return local.getChildFile (prefsFolder.getFileName());
    }
#else
    juce::ignoreUnused (customSettingsFolder);
#endif
    return prefsFolder;
}

bool isRecoveryId (std::string_view id)
{
    return id.size() == 32 &&
           std::all_of (id.begin(), id.end(), [] (char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

struct AutosaveManager::Session
{
    std::string id;
    std::unique_ptr<juce::InterProcessLock> lock; // entered
    juce::File entryFolder;
    /** The recovery copy written last (nothing yet: invalid File). */
    juce::File editFile;

    Session() = default;
    Session (const Session&) = delete;
    Session& operator= (const Session&) = delete;
    ~Session() { releaseLock (lock, id); }
};

AutosaveManager::AutosaveManager() = default;

AutosaveManager::~AutosaveManager() = default; // the lock is released, the files stay

void AutosaveManager::enable (const juce::File& folder, const juce::File& recoveryFolderParent)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    stateFolder = folder;
    recoveryParent = recoveryFolderParent == juce::File{} ? folder : recoveryFolderParent;
    if (const auto json = readJsonObject (stateFolder.getChildFile (recoveryFiles::settingsFileName)))
        currentSettings = settingsFromJson (*json);
    cleanUp(); // engine start: dead sessions' garbage (recovery.list itself deletes nothing)
}

juce::File AutosaveManager::recoveryRoot() const
{
    return isEnabled() ? recoveryParent.getChildFile (recoveryFiles::rootFolderName) : juce::File{};
}

std::optional<std::string> AutosaveManager::applySettings (const AutosaveSettings& newSettings)
{
    if (isEnabled())
    {
        const nlohmann::json json{{"autosave",
                                   {{"enabled", newSettings.enabled},
                                    {"intervalSeconds", newSettings.intervalSeconds},
                                    {"afterCommands", newSettings.afterCommands}}}};
        const auto file = stateFolder.getChildFile (recoveryFiles::settingsFileName);
        if (!stateFolder.createDirectory().wasOk() || !writeTextAtomically (file, json.dump (2) + "\n"))
            return "Cannot write the settings file " + file.getFullPathName().toStdString();
    }
    currentSettings = newSettings;
    if (!currentSettings.enabled && session != nullptr)
    {
        // Turned off: a copy that is no longer kept up to date must not be offered after a crash.
        removeSession();
        if (!pendingSince)
            pendingSince = Clock::now(); // turned on again: the unsaved changes get a copy after an interval
    }
    return std::nullopt;
}

std::optional<std::string> AutosaveManager::sessionId() const
{
    if (session == nullptr)
        return std::nullopt;
    return session->id;
}

void AutosaveManager::startOver (std::uint64_t generation)
{
    removeSession();
    knownGeneration = generation;
    pendingSince.reset();
    commandsSinceCopy = 0;
    liveTakes.clear();
    keptTakes.clear();
    copyDue = false;
}

void AutosaveManager::removeSession()
{
    if (session == nullptr)
        return;
    deleteCopy (session->editFile, session->entryFolder);
    session->entryFolder.deleteRecursively();
    session.reset(); // releases the lock
}

void AutosaveManager::noteCommand (model::Project* project, std::uint64_t generation, Clock::time_point now)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (!isEnabled())
        return;
    if (generation != knownGeneration)
        startOver (generation);
    if (project == nullptr)
        return;

    if (!project->savePoint().isDirty())
    {
        if (liveTakes.empty())
            startOver (generation); // saved (or back at the saved state): nothing to recover
        return;                     // T-108: unless a take is being recorded
    }

    if (!pendingSince)
        pendingSince = now;
    ++commandsSinceCopy;
}

AutosaveOutcome AutosaveManager::tick (model::Project* project, std::uint64_t generation, bool gesturesOpen,
                                       Clock::time_point now)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (!isEnabled() || project == nullptr)
        return AutosaveOutcome::idle;
    if (generation != knownGeneration)
        startOver (generation);

    if (!project->savePoint().isDirty())
    {
        if (!liveTakes.empty())
            return AutosaveOutcome::idle; // T-108: the take's copy stays while it is recorded
        const bool hadSession = session != nullptr;
        startOver (generation);
        return hadSession ? AutosaveOutcome::removed : AutosaveOutcome::idle;
    }

    if (!currentSettings.enabled || (!pendingSince && !copyDue))
        return AutosaveOutcome::idle;

    const bool dueByCommands = currentSettings.afterCommands > 0 && commandsSinceCopy >= currentSettings.afterCommands;
    const bool dueByTime =
        pendingSince && now - *pendingSince >= std::chrono::seconds (currentSettings.intervalSeconds);
    // T-108: a finished take is recovered from the store only once a copy refers to it: write one at once.
    if (!dueByCommands && !dueByTime && !copyDue)
        return AutosaveOutcome::idle;

    // A live gesture's state is no undo step's state and changes ~30 times a second: wait until it ends.
    if (gesturesOpen)
        return AutosaveOutcome::waitingForGesture;

    if (const auto problem = write (*project, generation))
    {
        juce::Logger::writeToLog ("Vibe DAW: autosave failed: " + juce::String (*problem));
        pendingSince = now; // retry after another interval
        commandsSinceCopy = 0;
        return AutosaveOutcome::failed;
    }

    pendingSince.reset();
    commandsSinceCopy = 0;
    return AutosaveOutcome::written;
}

void AutosaveManager::shutdown (model::Project* project, std::uint64_t generation)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (!isEnabled() || project == nullptr)
        return;
    if (generation != knownGeneration)
        startOver (generation);
    if (!project->savePoint().isDirty() && liveTakes.empty())
    {
        startOver (generation);
        return;
    }
    // A clean shutdown keeps the session's files; make them hold the last state (gestures or not: nothing follows).
    if (!currentSettings.enabled || !pendingSince)
        return;
    if (const auto problem = write (*project, generation))
        juce::Logger::writeToLog ("Vibe DAW: final autosave failed: " + juce::String (*problem));
    pendingSince.reset();
    commandsSinceCopy = 0;
}

bool AutosaveManager::takesChanged (model::Project* project, std::uint64_t generation)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (!isEnabled())
        return false;
    if (generation != knownGeneration)
        startOver (generation);

    std::vector<PartialTake> takes;
    if (project != nullptr)
        for (const auto& take : project->recorder().audioTakesInProgress())
            takes.push_back ({take.trackId, take.trackName, take.start.inSeconds(), take.startBeat, take.file, {}});
    if (takes.empty())
    {
        if (!liveTakes.empty())
        {
            liveTakes.clear();
            copyDue = true; // the next tick() writes a copy that holds the take (or removes a clean session)
        }
        return false;
    }

    liveTakes = std::move (takes);
    if (!currentSettings.enabled || project == nullptr)
        return false;
    // Now, not at the next interval: a crash during the first seconds of a take must not orphan its file either.
    // Known cost (accepted, see the class comment): synchronous on the message thread; for a never-saved project's
    // first copy write() copies its whole audio store first. The recording thread is not affected.
    if (const auto problem = write (*project, generation))
    {
        juce::Logger::writeToLog ("Vibe DAW: autosave at the take start failed: " + juce::String (*problem));
        return false;
    }
    pendingSince.reset(); // the copy holds every change so far
    commandsSinceCopy = 0;
    return true;
}

void AutosaveManager::restoredWithTakes (const std::vector<UnrecoveredTake>& unrecovered)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (!isEnabled() || session == nullptr)
        return;
    liveTakes.clear();
    keptTakes.clear();
    for (const auto& item : unrecovered)
        if (item.take.file.existsAsFile())
            keptTakes.push_back (item.take); // offered again (and discardable) if this session stops unsaved
    if (currentSettings.enabled)
    {
        copyDue = true; // the dispatcher runs tick() right after recovery.restore
        return;
    }
    // No copy will be written: takes.json must still lose the recovered takes, their files are in the store now (and
    // their names may be used again by a later recording).
    const auto takesFile = session->entryFolder.getChildFile (recoveryFiles::takesFileName);
    if (keptTakes.empty())
        takesFile.deleteFile();
    else if (!writeTextAtomically (takesFile, takesJson (keptTakes)))
        juce::Logger::writeToLog ("Vibe DAW: cannot write " + takesFile.getFullPathName());
}

void AutosaveManager::projectFileRead (const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    projectFileBase = {folder, projectFileHash (folder)};
}

void AutosaveManager::projectSaved (const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    projectFileBase = {folder, projectFileHash (folder)};
    if (!isEnabled())
        return;
    // Dead sessions' entries for this folder stay (deferred work; they are now listed as projectFileNewer). Only
    // files that are certainly garbage go.
    cleanUpProjectCopies (folder);
}

void AutosaveManager::cleanUpProjectCopies (const juce::File& projectFolder) const
{
    const auto folder = projectFolder.getChildFile (recoveryFiles::projectFolderName);
    if (!folder.isDirectory())
        return;
    const auto root = recoveryRoot();
    const auto cutoff = abandonedBefore();
    for (const auto& file : folder.findChildFiles (juce::File::findFiles, false, "*"))
    {
        auto name = file.getFileName();
        const bool temporary = name.startsWithChar ('.'); // a juce::TemporaryFile left by a crash mid-write
        if (temporary)
            name = name.substring (1);
        const auto id = name.substring (0, 32).toStdString();
        if (!isRecoveryId (id) || (session != nullptr && session->id == id))
            continue;
        if (!temporary)
        {
            if (name != juce::String (id) + recoveryFiles::editFileExtension)
                continue; // not ours
            if (root.getChildFile (juce::String (id)).isDirectory() || file.getLastModificationTime() > cutoff)
                continue; // it has an entry here (list() decides), or it may belong to another state folder
        }
        auto lock = takeLock (id);
        if (lock == nullptr)
            continue; // a running engine's session
        file.deleteFile();
        releaseLock (lock, id);
    }
    if (folder.getNumberOfChildFiles (juce::File::findFilesAndDirectories, "*") == 0)
        folder.deleteFile();
}

std::optional<std::string> AutosaveManager::write (model::Project& project, std::uint64_t generation)
{
    knownGeneration = generation;

    if (session == nullptr)
    {
        auto fresh = std::make_unique<Session>();
        fresh->id = juce::Uuid().toString().toLowerCase().toStdString();
        fresh->lock = takeLock (fresh->id);
        if (fresh->lock == nullptr)
            return "cannot lock the recovery session " + fresh->id;
        fresh->entryFolder = recoveryRoot().getChildFile (juce::String (fresh->id));
        session = std::move (fresh);
    }

    if (const auto created = session->entryFolder.createDirectory(); created.failed())
        return "cannot create " + session->entryFolder.getFullPathName().toStdString() + ": " +
               created.getErrorMessage().toStdString();

    const auto xml = model::flushedEditXml (project);
    if (xml == nullptr)
        return "cannot serialise the Edit";

    const auto projectFolder = project.folder();
    const bool saved = projectFolder != juce::File{};
    const auto editFile = saved ? projectCopyFor (projectFolder, session->id)
                                : session->entryFolder.getChildFile (recoveryFiles::editFileName);

    if (saved)
    {
        if (session->editFile != editFile)
            cleanUpProjectCopies (projectFolder); // first copy in this folder: leftovers of dead sessions
        if (const auto created = editFile.getParentDirectory().createDirectory(); created.failed())
            return "cannot create " + editFile.getParentDirectory().getFullPathName().toStdString();
    }
    else if (const auto problem = model::copyAudioStore (project.audioRoot(), session->entryFolder))
    {
        // A never-saved project's audio lives in a staging folder that a crash may leave behind or not.
        return problem->message;
    }

    // The copy moves (e.g. the first copy after restoring a projectFileNewer entry): the old copy stays until the new
    // copy and recovery.json pointing at it are on disk, so a crash at any point leaves a complete entry.
    const auto previousCopy = session->editFile;
    const bool moved = previousCopy != juce::File{} && previousCopy != editFile;
    // An engine that stopped before that deletion leaves the old copy in the entry folder, where inspectEntry falls
    // back to it: after a restart this session knows only the copy in the project folder, but the file is still there.
    const auto entryFolderCopy = session->entryFolder.getChildFile (recoveryFiles::editFileName);
    const bool entryFolderCopyIsOld = saved && entryFolderCopy.existsAsFile();

    const auto formatVersion = model::formatVersionFor (*xml);
    const auto entryFile = session->entryFolder.getChildFile (recoveryFiles::entryFileName);
    auto existing = readJsonObject (entryFile);
    const auto existingVersion =
        existing ? intField (*existing, "formatVersion", 1, 1, model::projectFiles::newestFormatVersion) : 1;
    if (existing && existingVersion < formatVersion)
    {
        // Only the number: the rest of the file, with the hash that says what the copy is based on, belongs to the old
        // copy.
        (*existing)["formatVersion"] = formatVersion;
        if (!writeTextAtomically (entryFile, existing->dump (2) + "\n"))
            return "cannot write " + entryFile.getFullPathName().toStdString();
        if (crashPointForTests && crashPointForTests (WriteStep::versionRaised))
            return "simulated crash after raising the format version";
    }

    if (!writeXmlAtomically (editFile, *xml))
        return "cannot write " + editFile.getFullPathName().toStdString();
    if (crashPointForTests && crashPointForTests (WriteStep::copyWritten))
        return "simulated crash after writing the copy";

    const auto snapshot = project.snapshot();
    // An old copy is still there after this write, and it may have layers: the number does not fall before the next
    // autosave.
    const bool oldCopyStays = moved || entryFolderCopyIsOld;
    nlohmann::json metadata{{"format", recoveryFiles::formatName},
                            {"formatVersion", oldCopyStays ? std::max (formatVersion, existingVersion) : formatVersion},
                            {"id", session->id},
                            {"savedAt", juce::Time::getCurrentTime().toISO8601 (true).toStdString()},
                            {"name", snapshot.name.value_or ("Untitled")},
                            {"trackCount", snapshot.tracks.size()}};
    if (saved)
    {
        metadata["projectPath"] = projectFolder.getFullPathName().toStdString();
        // The project file this session's state is based on (read or written by this engine), not the file as it is
        // now: a save by another engine in between must make the copy stale (projectFileNewer).
        if (projectFileBase.folder == projectFolder && projectFileBase.sha256)
            metadata["projectFileSha256"] = *projectFileBase.sha256;
    }

    if (!writeTextAtomically (entryFile, metadata.dump (2) + "\n"))
    {
        if (moved)
            deleteCopy (editFile, session->entryFolder); // recovery.json still points at the previous copy
        return "cannot write " + entryFile.getFullPathName().toStdString();
    }
    if (crashPointForTests && crashPointForTests (WriteStep::entryWritten))
        return "simulated crash after writing recovery.json";
    // T-108: the takes in progress (after recovery.json: an entry with takes is always a complete entry).
    // The unrecovered takes of a restored entry (keptTakes) stay listed too.
    const auto takesFile = session->entryFolder.getChildFile (recoveryFiles::takesFileName);
    auto takes = liveTakes;
    takes.insert (takes.end(), keptTakes.begin(), keptTakes.end());
    if (!takes.empty())
    {
        if (!writeTextAtomically (takesFile, takesJson (takes)))
            return "cannot write " + takesFile.getFullPathName().toStdString();
    }
    else if (takesFile.exists() && !takesFile.deleteFile())
        return "cannot delete " + takesFile.getFullPathName().toStdString();
    if (liveTakes.empty())
        copyDue = false; // this copy holds the finished take
    session->editFile = editFile;
    if (moved)
        deleteCopy (previousCopy, session->entryFolder);
    if (entryFolderCopyIsOld)
        deleteCopy (entryFolderCopy, session->entryFolder);
    return std::nullopt;
}

AutosaveManager::Inspected AutosaveManager::inspectEntry (const juce::File& entryFolder) const
{
    const auto id = entryFolder.getFileName().toStdString();
    const auto entryFile = entryFolder.getChildFile (recoveryFiles::entryFileName);
    const auto json = readJsonObject (entryFile);
    if (!json)
        return {std::nullopt, true}; // never completed (crash during the first write) or unreadable
    if (stringField (*json, "format") != recoveryFiles::formatName || stringField (*json, "id") != id)
        return {}; // not ours to delete
    const auto version = json->find ("formatVersion");
    if (version == json->end() || !version->is_number_integer() || version->get<std::int64_t>() < 1 ||
        version->get<std::int64_t>() > model::projectFiles::newestFormatVersion)
        return {}; // e.g. a newer build's entry

    RecoveryEntry entry;
    entry.id = id;
    entry.entryFolder = entryFolder;
    entry.savedAt = stringField (*json, "savedAt").value_or ("");
    entry.name = stringField (*json, "name").value_or ("Untitled");
    entry.trackCount = intField (*json, "trackCount", 0, 0, 1'000'000);

    if (const auto path = stringField (*json, "projectPath"))
    {
        const auto folder = model::projectFolderFromPath (*path);
        if (!std::holds_alternative<juce::File> (folder))
            return {};
        entry.projectFolder = std::get<juce::File> (folder);
        entry.editFile = projectCopyFor (*entry.projectFolder, id);
        if (const auto unsavedCopy = entryFolder.getChildFile (recoveryFiles::editFileName);
            !entry.editFile.existsAsFile() && unsavedCopy.existsAsFile())
        {
            // A never-saved project's copy with its audio, left in the entry folder (the copy moved to the entry
            // folder and the project copy is gone): offer it as never-saved work, never as the folder's project.
            entry.projectFolder.reset();
            entry.editFile = unsavedCopy;
            entry.partialTakes = readPartialTakes (entryFolder, std::get<juce::File> (folder));
            return {std::move (entry), false};
        }
        if (!entry.editFile.existsAsFile())
        {
            // The copy was deleted with the folder still there: nothing to recover. A missing folder may come back
            // (moved back, drive mounted again) for a while.
            const bool gone =
                entry.projectFolder->isDirectory() || entryFile.getLastModificationTime() < abandonedBefore();
            return {std::nullopt, gone};
        }
        entry.projectFileSha256 = stringField (*json, "projectFileSha256");
        entry.projectFileNewer =
            !entry.projectFileSha256 || projectFileHash (*entry.projectFolder) != entry.projectFileSha256;
    }
    else
    {
        entry.editFile = entryFolder.getChildFile (recoveryFiles::editFileName);
        if (!entry.editFile.existsAsFile())
            return {std::nullopt, true};
    }
    entry.partialTakes = readPartialTakes (entryFolder, entry.projectFolder);
    return {std::move (entry), false};
}

void AutosaveManager::cleanUp() const
{
    JUCE_ASSERT_MESSAGE_THREAD;
    const auto root = recoveryRoot();
    if (root == juce::File{} || !root.isDirectory())
        return;

    std::vector<juce::File> projectFolders;
    for (const auto& folder : root.findChildFiles (juce::File::findDirectories, false, "*"))
    {
        const auto id = folder.getFileName().toStdString();
        // Never probe our own session's lock (POSIX record locks are per process: probing would release it).
        if (!isRecoveryId (id) || (session != nullptr && session->id == id))
            continue;
        // The lock is taken before an entry folder is created and released after it is deleted: unlocked = dead.
        auto lock = takeLock (id);
        if (lock == nullptr)
            continue; // a running engine's session
        auto [entry, garbage] = inspectEntry (folder);
        if (garbage)
        {
            if (entry)
                deleteCopy (entry->editFile, folder);
            folder.deleteRecursively();
        }
        else if (entry && entry->projectFolder &&
                 std::find (projectFolders.begin(), projectFolders.end(), *entry->projectFolder) ==
                     projectFolders.end())
        {
            projectFolders.push_back (*entry->projectFolder);
        }
        releaseLock (lock, id);
    }

    // Leftover temporary files (and old orphaned copies) in the recoverable projects' recovery/ folders.
    for (const auto& projectFolder : projectFolders)
        cleanUpProjectCopies (projectFolder);
}

std::vector<RecoveryEntry> AutosaveManager::list() const
{
    JUCE_ASSERT_MESSAGE_THREAD;
    std::vector<std::pair<juce::Time, RecoveryEntry>> found;
    const auto root = recoveryRoot();
    if (root == juce::File{} || !root.isDirectory())
        return {};

    for (const auto& folder : root.findChildFiles (juce::File::findDirectories, false, "*"))
    {
        const auto id = folder.getFileName().toStdString();
        // Never probe our own session's lock (POSIX record locks are per process: probing would release it).
        if (!isRecoveryId (id) || (session != nullptr && session->id == id))
            continue;
        // The lock is taken before an entry folder is created and released after it is deleted: unlocked = dead.
        auto lock = takeLock (id);
        if (lock == nullptr)
            continue; // a running engine's session
        auto inspected = inspectEntry (folder);
        releaseLock (lock, id);
        if (inspected.entry) // garbage is left for cleanUp()
            found.emplace_back (folder.getChildFile (recoveryFiles::entryFileName).getLastModificationTime(),
                                std::move (*inspected.entry));
    }

    std::sort (found.begin(), found.end(), [] (const auto& a, const auto& b)
               { return a.first != b.first ? a.first > b.first : a.second.id < b.second.id; });
    std::vector<RecoveryEntry> entries;
    entries.reserve (found.size());
    for (auto& [time, entry] : found)
        entries.push_back (std::move (entry));
    return entries;
}

std::optional<RecoveryEntry> AutosaveManager::find (std::string_view id) const
{
    if (!isRecoveryId (id))
        return std::nullopt;
    for (auto& entry : list())
        if (entry.id == id)
            return entry;
    return std::nullopt;
}

std::variant<std::unique_ptr<model::Project>, model::ProjectFileFailure>
AutosaveManager::load (tracktion::Engine& engine, const RecoveryEntry& entry,
                       std::vector<UnrecoveredTake>* unrecovered) const
{
    JUCE_ASSERT_MESSAGE_THREAD;
    auto loaded =
        model::loadProjectFromEditFile (engine, entry.editFile, entry.projectFolder.value_or (entry.entryFolder));
    if (std::holds_alternative<model::ProjectFileFailure> (loaded))
        return loaded;

    auto& project = *std::get<std::unique_ptr<model::Project>> (loaded);
    if (entry.projectFolder && !entry.projectFileNewer)
    {
        versioning::projectFileOpened (project); // version links (the parent of the next version); read only
    }
    else if (entry.projectFolder)
    {
        // projectFileNewer: a never-saved project now, so a stale copy can never be saved over the newer project
        // file. It needs only the audio its Edit references (the undo history starts empty), in its own staging
        // folder; hard links in the entry folder save the first autosave from copying it again (see the class
        // comment).
        std::set<juce::String> referenced;
        collectStoreReferences (project.edit().state, referenced);
        const auto audioFolder = juce::String (model::projectFiles::audioFolderName);
        const auto fromFolder = entry.projectFolder->getChildFile (audioFolder);
        const auto toFolder = project.stagingRoot().getChildFile (audioFolder);
        const auto entryAudio = entry.entryFolder.getChildFile (audioFolder);
        for (const auto& name : referenced)
        {
            const auto source = fromFolder.getChildFile (name);
            if (!source.existsAsFile())
                continue; // missing in the project too: the clip stays offline, like after project.open
            const auto target = toFolder.getChildFile (name);
            if (!toFolder.createDirectory().wasOk() || !copyDurably (source, target))
                return model::ProjectFileFailure{model::ProjectFileError::ioError,
                                                 "Cannot copy an audio file of the recovered project",
                                                 target.getFullPathName().toStdString()};
            if (const auto link = entryAudio.getChildFile (name);
                !link.existsAsFile() && entryAudio.createDirectory().wasOk())
            {
                std::error_code ignored; // best effort: without the link the first autosave copies the file
                std::filesystem::create_hard_link (toPath (target), toPath (link), ignored);
            }
        }
        project.setFolder (juce::File{});
    }
    else
    {
        // A never-saved project (again): its audio goes to its own staging folder, so the entry may be deleted later.
        if (const auto problem = model::copyAudioStore (entry.entryFolder, project.stagingRoot()))
            return model::ProjectFileFailure{model::ProjectFileError::ioError, problem->message, problem->path};
        project.setFolder (juce::File{});
    }

    // T-108: the takes being recorded when the engine stopped, now that the project has its final audio root. Their
    // insertion is no undo step: the history starts empty.
    for (const auto& take : entry.partialTakes)
        if (const auto problem = model::insertRecoveredTake (
                project, take.trackId, tracktion::TimePosition::fromSeconds (take.startSeconds), take.file))
        {
            juce::Logger::writeToLog ("Vibe DAW: a partial recording could not be recovered (" +
                                      take.file.getFullPathName() + "): " + juce::String (*problem));
            if (unrecovered != nullptr)
                unrecovered->push_back ({take, *problem});
        }
    if (!entry.partialTakes.empty())
    {
        project.settlePendingChanges();
        project.undoManager().clearUndoHistory();
    }

    // Recovered work is unsaved and stored in no version (ADR-089), whatever head.json says about the project file.
    project.savePoint().markUnsaved();
    project.savePoint().markUnversioned();
    return loaded;
}

bool AutosaveManager::adopt (const RecoveryEntry& entry, std::uint64_t generation)
{
    auto lock = takeLock (entry.id);
    if (lock == nullptr)
        return false;
    startOver (generation);
    session = std::make_unique<Session>();
    session->id = entry.id;
    session->lock = std::move (lock);
    session->entryFolder = entry.entryFolder;
    session->editFile = entry.editFile;
    if (entry.projectFolder && !entry.projectFileNewer)
        projectFileBase = {*entry.projectFolder, entry.projectFileSha256}; // matched the project file when listed
    return true;
}

bool AutosaveManager::discard (const RecoveryEntry& entry) const
{
    auto lock = takeLock (entry.id);
    if (lock == nullptr)
        return false; // another engine has taken it over
    bool takesDeleted = true;
    for (const auto& take : entry.partialTakes) // T-108: the user's decision; inspectEntry checked the names
        takesDeleted = take.file.deleteFile() && takesDeleted;
    deleteCopy (entry.editFile, entry.entryFolder);
    const bool deleted = takesDeleted && entry.entryFolder.deleteRecursively() && !entry.editFile.existsAsFile();
    releaseLock (lock, entry.id);
    return deleted;
}
} // namespace vibe::recovery
