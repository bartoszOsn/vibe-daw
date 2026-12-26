#include "vibe/model/ProjectFile.h"

#include "vibe/audio/InstrumentLayers.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
#include "vibe/model/Sidechain.h"
#include "vibe/model/TrackInputs.h"

#include "vibe/Version.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>

namespace vibe::model
{
namespace
{
ProjectFileFailure failure (ProjectFileError error, std::string message, const juce::File& file = {})
{
    return ProjectFileFailure{error, std::move (message),
                              file == juce::File{} ? std::string{} : file.getFullPathName().toStdString()};
}

/** Writes `file` atomically: a temporary sibling file is written and then renamed over the target. */
template <typename WriteFn>
bool writeAtomically (const juce::File& file, WriteFn&& write)
{
    juce::TemporaryFile temp (file, juce::TemporaryFile::useHiddenFile);
    if (!write (temp.getFile()))
        return false; // the TemporaryFile destructor deletes the partial file

    return temp.overwriteTargetFileWithTemporary();
}

std::string manifestText (int formatVersion)
{
    const nlohmann::json manifest{
        {"format", projectFiles::formatName}, {"formatVersion", formatVersion}, {"appVersion", vibe::version::string}};
    return manifest.dump (2) + "\n";
}

/** The format version in vibe.json; 0 if there is none that can be read. */
std::int64_t manifestVersion (const juce::File& manifestFile)
{
    const auto manifest =
        nlohmann::json::parse (manifestFile.loadFileAsString().toStdString(), nullptr, /*allow_exceptions*/ false);
    if (!manifest.is_object())
        return 0;
    const auto version = manifest.find ("formatVersion");
    return version != manifest.end() && version->is_number_integer() ? version->get<std::int64_t>() : 0;
}

/** Checks vibe.json; returns a failure message, or an empty string if the manifest is usable. */
std::string checkManifest (const juce::File& manifestFile)
{
    if (!manifestFile.existsAsFile())
        return "Not a Vibe project: missing " + std::string (projectFiles::manifestFileName);

    const auto manifest =
        nlohmann::json::parse (manifestFile.loadFileAsString().toStdString(), nullptr, /*allow_exceptions*/ false);
    if (manifest.is_discarded() || !manifest.is_object())
        return "Corrupt project manifest (not a JSON object)";

    const auto format = manifest.find ("format");
    if (format == manifest.end() || *format != projectFiles::formatName)
        return "Not a Vibe project manifest (format is not \"" + std::string (projectFiles::formatName) + "\")";

    const auto version = manifest.find ("formatVersion");
    if (version == manifest.end() || !version->is_number_integer() || version->get<std::int64_t>() < 1)
        return "Corrupt project manifest (formatVersion must be a positive integer)";

    if (version->get<std::int64_t>() > projectFiles::newestFormatVersion)
        return "Project was saved by a newer version of Vibe DAW (format version " + version->dump() +
               ", this build supports up to " + std::to_string (projectFiles::newestFormatVersion) + ")";

    return {};
}

/** True for the hidden temporary files writeAtomically() creates next to `target`
    (juce::TemporaryFile with useHiddenFile: ".<stem>_temp<hex><ext>"). */
bool isTempFileFor (const juce::String& name, const juce::File& target)
{
    return name.startsWith ("." + target.getFileNameWithoutExtension() + "_temp") &&
           name.endsWith (target.getFileExtension());
}

/** True if `entry` (a direct child of a project folder) is something Vibe itself puts there. */
bool isOwnEntry (const juce::File& entry, const juce::File& folder)
{
    const auto name = entry.getFileName();
    const auto manifest = folder.getChildFile (projectFiles::manifestFileName);
    const auto editFile = folder.getChildFile (projectFiles::editFileName);

    if (entry.isDirectory())
        return name == projectFiles::audioFolderName || name == projectFiles::versionsFolderName;

    return name == projectFiles::manifestFileName || name == projectFiles::editFileName ||
           isTempFileFor (name, manifest) || isTempFileFor (name, editFile);
}

/** Decides whether saveProject may write into the existing directory `folder`; returns a failure message
    or an empty string. See saveProject in ProjectFile.h for the rules. */
std::string checkExistingFolderForSave (const Project& project, const juce::File& folder)
{
    if (folder == project.folder())
        return {}; // our own folder (re-save, or save-as to the current path)

    // Hidden entries count: a `*.vibe` folder holding e.g. only `.git` is not empty.
    const auto entries = folder.findChildFiles (juce::File::findFilesAndDirectories, false, "*");
    if (!std::all_of (entries.begin(), entries.end(), [&folder] (const auto& e) { return isOwnEntry (e, folder); }))
        return "Folder exists, is not empty and is not this project's folder or an incomplete Vibe save; refusing "
               "to overwrite it";

    // T-079: a non-empty versions/ folder holds another project's versions; they must not show up as (or be
    // switched to as) versions of this project.
    if (const auto versions = folder.getChildFile (projectFiles::versionsFolderName);
        versions.isDirectory() && versions.getNumberOfChildFiles (juce::File::findFilesAndDirectories, "*") > 0)
        return "Folder contains project versions (versions/) of another project; save as into it is refused (open "
               "it, or choose a new or empty folder)";

    // Manifest and Edit file both present: a complete project (possibly of a newer format) - not ours to replace.
    if (folder.getChildFile (projectFiles::manifestFileName).existsAsFile() &&
        folder.getChildFile (projectFiles::editFileName).existsAsFile())
        return "Folder is another Vibe project; save as over a different project is refused (open it, or choose a "
               "new or empty folder)";

    return {}; // empty, or an incomplete save of ours
}

/** Checks the loaded project against the schema (generated parser = single source of the ranges). Every tempo
    and time signature change is checked, not only the first one that project.get reports. Returns a failure
    message, or an empty string. */
std::string checkLoadedProject (const Project& project)
{
    auto snapshot = project.snapshot();
    const auto check = [&snapshot] (const std::string& what) -> std::string
    {
        if (!std::isfinite (snapshot.tempoBpm)) // the generated range check lets NaN through
            return what + "tempoBpm: must be a finite number";
        try
        {
            (void)nlohmann::json (snapshot).get<schema::Project>();
        }
        catch (const schema::SchemaError& e)
        {
            auto reason = std::string (e.what());
            if (reason.rfind ("Project.", 0) == 0)
                reason.erase (0, std::string_view ("Project.").size());
            return what + reason;
        }
        return {};
    };

    if (auto problem = check ({}); !problem.empty())
        return problem;

    auto& tempoSequence = const_cast<tracktion::Edit&> (project.edit()).tempoSequence;
    for (int i = 1; i < tempoSequence.getNumTempos(); ++i)
    {
        snapshot.tempoBpm = tempoSequence.getTempo (i)->getBpm();
        if (auto problem = check ("tempo change " + std::to_string (i) + ": "); !problem.empty())
            return problem;
    }
    for (int i = 1; i < tempoSequence.getNumTimeSigs(); ++i)
    {
        const auto* timeSig = tempoSequence.getTimeSig (i);
        snapshot.tempoBpm = tempoSequence.getTempo (0)->getBpm();
        snapshot.timeSignature.numerator = timeSig->numerator.get();
        snapshot.timeSignature.denominator = timeSig->denominator.get();
        if (auto problem = check ("time signature change " + std::to_string (i) + ": "); !problem.empty())
            return problem;
    }
    return {};
}
} // namespace

std::optional<std::string> absolutePathProblem (std::string_view path, PathRules rules)
{
    if (rules == PathRules::native)
    {
#if JUCE_WINDOWS
        rules = PathRules::windows;
#else
        rules = PathRules::posix;
#endif
    }

    if (path.empty())
        return "Project path is empty";

    if (path.front() == '~')
        return "Project path must be absolute; '~' is not expanded: " + std::string (path);

    if (rules == PathRules::posix)
    {
        if (path.front() != '/')
            return "Project path must be absolute (start with /): " + std::string (path);
        return std::nullopt;
    }

    const auto isSeparator = [] (char c) { return c == '\\' || c == '/'; };
    const auto isDriveLetter = [] (char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };

    if (path.size() >= 3 && isDriveLetter (path[0]) && path[1] == ':' && isSeparator (path[2]))
        return std::nullopt; // X:\...

    if (path.size() >= 3 && isSeparator (path[0]) && isSeparator (path[1]) && !isSeparator (path[2]))
        return std::nullopt; // UNC \\server\share\... (also \\?\ and \\.\ forms)

    return "Project path must be absolute (X:\\... or \\\\server\\share\\...); drive-relative and "
           "root-relative paths are not allowed: " +
           std::string (path);
}

std::variant<juce::File, ProjectFileFailure> projectFolderFromPath (std::string_view path)
{
    if (path.empty())
        return failure (ProjectFileError::invalidPath, "Project path is empty");

    if (path.find ('\0') != std::string_view::npos)
        return failure (ProjectFileError::invalidPath, "Project path contains a NUL character");

    if (auto problem = absolutePathProblem (path))
        return failure (ProjectFileError::invalidPath, std::move (*problem));

    const auto text = juce::String::fromUTF8 (path.data(), static_cast<int> (path.size()));

    const juce::File folder (text);
    const auto fileName = folder.getFileName();
    const auto extension = juce::String (projectFiles::folderExtension);
    if (!fileName.endsWithIgnoreCase (extension) || fileName.length() <= extension.length())
        return failure (ProjectFileError::invalidPath, "Project path must name a folder ending in " +
                                                           std::string (projectFiles::folderExtension) +
                                                           ", e.g. /path/to/song.vibe: " + std::string (path));

    return folder;
}

int formatVersionFor (const juce::XmlElement& editXml)
{
    const auto isTrack = [] (const juce::XmlElement& element)
    { return element.hasTagName (tracktion::IDs::TRACK) || element.hasTagName (tracktion::IDs::FOLDERTRACK); };
    for (const auto* child : editXml.getChildIterator())
    {
        if (child->hasTagName (tracktion::IDs::PLUGIN) &&
            child->getStringAttribute (tracktion::IDs::type) == audio::InstrumentRackPlugin::xmlTypeName)
            return 2; // the rack may be empty
        if (child->hasTagName (tracktion::IDs::TRACK) && editXml.hasTagName (tracktion::IDs::TRACK))
            return 2; // a layer; the tracks of a group are in a FOLDERTRACK
        if (isTrack (*child) && formatVersionFor (*child) == 2)
            return 2;
    }
    return 1;
}

/** The Edit as XML, with the current plugin and track state flushed into it, leaving no undo actions.

    Edit::flushState() writes state that the Edit does not keep in its tree all the time (plugin chunks, plugin
    descriptions, programs, track state, ...) through the Edit's UndoManager. That state changes outside
    commands: Tracktion rewrites a hosted plugin's description when it prepares it for playback or rendering
    (ExternalPlugin::initialise), and plugins change their own chunks. So the flush is recorded in a transaction of
    its own, the XML is taken, and the transaction is undone: the live tree and the undo history are as before,
    for any plugin. Undoing a bus layout would make Tracktion apply that layout to the running plugin, so the
    current layouts are stored outside the undo history first and the flush records none.
    Exception-safe: the flush is reverted on any exit. */
std::unique_ptr<juce::XmlElement> flushedEditXml (Project& project)
{
    auto& edit = project.edit();
    auto& undoManager = project.undoManager();

    for (auto* plugin : tracktion::getAllPlugins (edit, true))
        storeBusLayoutOutsideUndo (*plugin);

    struct RevertFlush
    {
        juce::UndoManager& undoManager;
        ~RevertFlush() { undoManager.undoCurrentTransactionOnly(); } // no-op if the flush recorded nothing
    };

    undoManager.beginNewTransaction();
    const RevertFlush revert{undoManager};
    edit.flushState();
    // T-211: Tracktion's flush leaves out a command value that equals the value played at this moment, although the
    // plugin's chunk may still hold another one.
    for (auto* plugin : tracktion::getAllPlugins (edit, true))
        if (dynamic_cast<tracktion::ExternalPlugin*> (plugin) != nullptr)
            writeCommandValues (*plugin, plugin->state, &undoManager);
    auto xml = edit.state.createXml();
    if (xml != nullptr)
        stripRuntimeInputState (*xml); // T-071: arm state and Tracktion's input assignments are not saved
    return xml;
}

std::variant<std::monostate, ProjectFileFailure>
saveProject (Project& project, const juce::File& folder,
             const std::function<bool (const juce::File&)>& crashAfterWriting)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    const auto manifestFile = folder.getChildFile (projectFiles::manifestFileName);

    if (folder.existsAsFile())
        return failure (ProjectFileError::invalidPath, "A file (not a folder) exists at the project path", folder);

    if (folder.isDirectory())
    {
        // Never write into an unrelated folder (e.g. one the user named *.vibe by accident) or another project.
        if (const auto problem = checkExistingFolderForSave (project, folder); !problem.empty())
            return failure (ProjectFileError::invalidPath, problem, folder);
    }
    else if (const auto created = folder.createDirectory(); created.failed())
    {
        return failure (ProjectFileError::ioError,
                        "Cannot create project folder: " + created.getErrorMessage().toStdString(), folder);
    }

    const auto audioFolder = folder.getChildFile (projectFiles::audioFolderName);
    if (const auto created = audioFolder.createDirectory(); created.failed())
        return failure (ProjectFileError::ioError,
                        "Cannot create audio folder: " + created.getErrorMessage().toStdString(), audioFolder);

    // "Save as" and the first save of a never-saved project: bring the imported audio along (T-021), before the
    // Edit file that references it is written.
    if (const auto problem = copyAudioStore (project.audioRoot(), folder))
        return failure (ProjectFileError::ioError, problem->message, juce::File (problem->path));

    const auto xml = flushedEditXml (project);

    const auto editFile = folder.getChildFile (projectFiles::editFileName);
    if (xml == nullptr)
        return failure (ProjectFileError::ioError, "Cannot write the Edit file", editFile);

    const auto simulatedCrash = [&crashAfterWriting] (const juce::File& written)
    { return crashAfterWriting && crashAfterWriting (written); };
    const auto version = formatVersionFor (*xml);
    const auto writeManifest = [&manifestFile, manifest = manifestText (version)]
    {
        return writeAtomically (
            manifestFile, [&manifest] (const juce::File& f)
            { return f.replaceWithText (juce::String::fromUTF8 (manifest.c_str()), false, false, "\n"); });
    };

    // Manifest first: if the save is interrupted before the Edit file is written, the folder is still
    // recognisably ours (see checkExistingFolderForSave) and the next save to it succeeds. But a version that falls is
    // written last: until then the old Edit file has layers, which must not be under a 1 (ADR T-137-6).
    const bool versionFalls = manifestVersion (manifestFile) > version;
    if (!versionFalls)
    {
        if (!writeManifest())
            return failure (ProjectFileError::ioError, "Cannot write the project manifest", manifestFile);
        if (simulatedCrash (manifestFile))
            return failure (ProjectFileError::ioError, "Simulated crash", manifestFile);
    }

    if (!writeAtomically (editFile, [&xml] (const juce::File& f) { return xml->writeTo (f); }))
        return failure (ProjectFileError::ioError, "Cannot write the Edit file", editFile);
    if (simulatedCrash (editFile))
        return failure (ProjectFileError::ioError, "Simulated crash", editFile);

    // The project is saved whether or not this works: a 2 without layers does no harm, and the next save corrects it.
    if (versionFalls && !writeManifest())
        juce::Logger::writeToLog ("Vibe DAW: cannot write " + manifestFile.getFullPathName());

    project.setFolder (folder); // relative audio paths now resolve in this folder
    return std::monostate{};
}

std::variant<std::unique_ptr<Project>, ProjectFileFailure> openProject (tracktion::Engine& engine,
                                                                        const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    if (!folder.exists())
        return failure (ProjectFileError::notFound, "Project folder does not exist", folder);

    if (!folder.isDirectory())
        return failure (ProjectFileError::invalidProject, "Project path is a file, not a project folder", folder);

    const auto manifestFile = folder.getChildFile (projectFiles::manifestFileName);
    if (const auto problem = checkManifest (manifestFile); !problem.empty())
        return failure (ProjectFileError::invalidProject, problem, manifestFile);

    const auto editFile = folder.getChildFile (projectFiles::editFileName);
    if (!editFile.existsAsFile())
        return failure (ProjectFileError::invalidProject,
                        "Corrupt project: missing Edit file " + std::string (projectFiles::editFileName), editFile);

    return loadProjectFromEditFile (engine, editFile, folder);
}

std::variant<std::unique_ptr<Project>, ProjectFileFailure>
loadProjectFromEditFile (tracktion::Engine& engine, const juce::File& editFile, const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    const auto xml = juce::parseXML (editFile);
    if (xml == nullptr)
        return failure (ProjectFileError::invalidProject, "Corrupt project: the Edit file is not valid XML", editFile);

    if (!xml->hasTagName (tracktion::IDs::EDIT.toString()))
        return failure (ProjectFileError::invalidProject, "Corrupt project: the Edit file has no EDIT root element",
                        editFile);

    auto state = juce::ValueTree::fromXml (*xml);
    if (!state.isValid())
        return failure (ProjectFileError::invalidProject, "Corrupt project: cannot read the Edit state", editFile);

    // Edit::flushState (on the next save) requires an app version.
    if (state.getProperty (tracktion::IDs::appVersion).toString().isEmpty())
        state.setProperty (tracktion::IDs::appVersion, engine.getPropertyStorage().getApplicationVersion(), nullptr);

    auto id = tracktion::ProjectItemID::fromProperty (state, tracktion::IDs::projectID);
    if (!id.isValid())
        id = tracktion::ProjectItemID::createNewID (0);

    tracktion::Edit::Options options{engine, state, id};
    options.role = tracktion::Edit::forEditing;
    options.editFileRetriever = [editFile] { return editFile; };
    options.numAudioTracks = 0; // load exactly the saved tracks
    // Only used if the file has no master volume; a stored master volume (e.g. -3 dB, Tracktion's default for
    // projects saved before T-049) is kept.
    options.defaultMasterVolumedB = newProjectMasterVolumeDb;

    auto edit = tracktion::Edit::createEdit (std::move (options));
    if (edit == nullptr)
        return failure (ProjectFileError::invalidProject, "Corrupt project: cannot load the Edit", editFile);

    // Same post-load steps as Project::createEmpty: materialise lazily created state outside the undo
    // history, perform Tracktion's deferred follow-up changes (e.g. re-sorting out-of-order tracks, which
    // would otherwise become a stray undo step when the message loop runs), then start with an empty history.
    edit->getSceneList();

    // Notes from Edits not written by Vibe have no note ids (Clips.h); give them one before the first query.
    assignMissingNoteIds (*edit);
    // Audio clips saved before T-022 (or by other hosts) may allow proxies; play them directly, like new clips.
    useDirectAudioPlayback (*edit);
    removeInvalidSidechains (*edit); // T-136: an older Vibe may have deleted a source or closed a loop

    auto project = std::make_unique<Project> (std::move (edit));
    project->setFolder (folder); // before anything reads clips: relative audio paths resolve in this folder
    project->settlePendingChanges();
    project->undoManager().clearUndoHistory();
    if (const auto problem = checkLoadedProject (*project); !problem.empty())
        return failure (ProjectFileError::invalidProject, "Corrupt project: " + problem, editFile);

    return project;
}
} // namespace vibe::model
