#include "vibe/versioning/ProjectVersions.h"

#include "vibe/model/ProjectFile.h"

#include "vibe/Version.h"

#include <juce_cryptography/juce_cryptography.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>

namespace vibe::versioning
{
namespace
{
VersionFailure failure (VersionError error, std::string message, const juce::File& file = {})
{
    return VersionFailure{error, std::move (message),
                          file == juce::File{} ? std::string{} : file.getFullPathName().toStdString()};
}

/** The number of a version id `v<n>` (n >= 1, no leading zeros, at most 9 digits), or nothing. Ids are also
    folder names, so anything else (path separators, "..") is rejected here. */
std::optional<std::uint32_t> idNumber (std::string_view id)
{
    if (id.size() < 2 || id.size() > 10 || id.front() != 'v' || id[1] == '0')
        return std::nullopt;

    std::uint32_t number = 0;
    for (const auto c : id.substr (1))
    {
        if (c < '0' || c > '9')
            return std::nullopt;
        number = number * 10 + static_cast<std::uint32_t> (c - '0');
    }
    return number;
}

std::string idFor (std::uint32_t number)
{
    return "v" + std::to_string (number);
}

/** Writes `text` to `file` atomically (temporary sibling, then rename), like the project files. */
bool writeTextAtomically (const juce::File& file, const std::string& text)
{
    juce::TemporaryFile temp (file, juce::TemporaryFile::useHiddenFile);
    if (!temp.getFile().replaceWithText (juce::String::fromUTF8 (text.c_str()), false, false, "\n"))
        return false;
    return temp.overwriteTargetFileWithTemporary();
}

bool writeXmlAtomically (const juce::File& file, const juce::XmlElement& xml)
{
    juce::TemporaryFile temp (file, juce::TemporaryFile::useHiddenFile);
    if (!xml.writeTo (temp.getFile()))
        return false;
    return temp.overwriteTargetFileWithTemporary();
}

nlohmann::json metadataJson (const VersionInfo& info, int formatVersion)
{
    nlohmann::json json{{"format", versionFiles::formatName},
                        {"formatVersion", formatVersion},
                        {"appVersion", vibe::version::string},
                        {"id", info.id},
                        {"name", info.name},
                        {"timestamp", info.timestamp},
                        {"auto", info.automatic}};
    if (info.note)
        json["note"] = *info.note;
    if (info.parent)
        json["parent"] = *info.parent;
    return json;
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

std::optional<std::string> optionalString (const nlohmann::json& json, const char* key)
{
    const auto it = json.find (key);
    if (it == json.end() || !it->is_string())
        return std::nullopt;
    return it->get<std::string>();
}

/** Reads `versions/<id>/version.json`; nothing if the version is incomplete, corrupt or of a newer format. */
std::optional<VersionInfo> readVersion (const juce::File& projectFolder, const std::string& id)
{
    const auto folder = versionsFolder (projectFolder).getChildFile (juce::String (id));
    if (!folder.getChildFile (versionFiles::editFileName).existsAsFile())
        return std::nullopt;

    const auto json = readJsonObject (folder.getChildFile (versionFiles::metadataFileName));
    if (!json || optionalString (*json, "format") != versionFiles::formatName || optionalString (*json, "id") != id)
        return std::nullopt;

    const auto format = json->find ("formatVersion");
    if (format == json->end() || !format->is_number_integer() || format->get<std::int64_t>() < 1 ||
        format->get<std::int64_t>() > model::projectFiles::newestFormatVersion)
        return std::nullopt;

    VersionInfo info;
    info.id = id;
    info.name = optionalString (*json, "name").value_or (id);
    info.note = optionalString (*json, "note");
    info.timestamp = optionalString (*json, "timestamp").value_or (std::string{});
    info.parent = optionalString (*json, "parent");
    const auto automatic = json->find ("auto");
    info.automatic = automatic != json->end() && automatic->is_boolean() && automatic->get<bool>();
    return info;
}

/** Numbers of all `v<n>` folders, complete or not (a new id must not reuse a half-written folder). */
std::vector<std::uint32_t> versionFolderNumbers (const juce::File& projectFolder)
{
    std::vector<std::uint32_t> numbers;
    for (const auto& entry : versionsFolder (projectFolder).findChildFiles (juce::File::findDirectories, false, "v*"))
        if (const auto number = idNumber (entry.getFileName().toStdString()))
            numbers.push_back (*number);
    std::sort (numbers.begin(), numbers.end());
    return numbers;
}

juce::File headFile (const juce::File& projectFolder)
{
    return versionsFolder (projectFolder).getChildFile (versionFiles::headFileName);
}

/** Lower-case hex SHA-256 of the project file's bytes, or nothing if it cannot be read completely. */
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

/** Writes head.json. `projectFileIsCurrent` is recorded only together with the project file's hash; if the file
    cannot be hashed, the head claims nothing about it. */
bool writeHead (const juce::File& projectFolder, const std::string& current, bool projectFileIsCurrent)
{
    const auto folder = versionsFolder (projectFolder);
    if (folder.createDirectory().failed())
        return false;
    nlohmann::json head{{"current", current}, {"projectFileIsCurrent", false}};
    if (projectFileIsCurrent)
    {
        if (const auto hash = projectFileHash (projectFolder))
        {
            head["projectFileIsCurrent"] = true;
            head["projectFileSha256"] = *hash;
        }
    }
    return writeTextAtomically (headFile (projectFolder), head.dump (2) + "\n");
}

/** Validates and normalises a name or note: trimmed, 1..maxLength characters (a note may be empty: none). */
std::variant<std::optional<std::string>, VersionFailure> checkText (const std::string& text, int maxLength,
                                                                    bool required, const char* param)
{
    const auto trimmed = juce::String::fromUTF8 (text.data(), static_cast<int> (text.size())).trim();
    if (trimmed.isEmpty())
    {
        if (required)
            return VersionFailure{VersionError::invalidName, std::string (param) + ": must not be empty", param};
        return std::optional<std::string>{};
    }
    if (trimmed.length() > maxLength)
        return VersionFailure{VersionError::invalidName,
                              std::string (param) + ": at most " + std::to_string (maxLength) + " characters", param};
    return std::optional<std::string>{trimmed.toStdString()};
}
} // namespace

juce::File versionsFolder (const juce::File& projectFolder)
{
    return projectFolder.getChildFile (model::projectFiles::versionsFolderName);
}

std::vector<VersionInfo> listVersions (const juce::File& projectFolder)
{
    std::vector<VersionInfo> versions;
    if (projectFolder == juce::File{})
        return versions;
    for (const auto number : versionFolderNumbers (projectFolder))
        if (auto info = readVersion (projectFolder, idFor (number)))
            versions.push_back (std::move (*info));
    return versions;
}

bool versionExists (const juce::File& projectFolder, std::string_view id)
{
    return projectFolder != juce::File{} && idNumber (id).has_value() &&
           readVersion (projectFolder, std::string (id)).has_value();
}

std::variant<VersionInfo, VersionFailure> saveVersion (model::Project& project, const std::string& name,
                                                       const std::optional<std::string>& note, bool automatic,
                                                       bool liveChangesOpen)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    const auto projectFolder = project.folder();
    if (projectFolder == juce::File{})
        return failure (VersionError::noPath, "The project has never been saved; save it with project.save first");

    auto checkedName = checkText (name, versionFiles::maxNameLength, true, "params.name");
    if (auto* problem = std::get_if<VersionFailure> (&checkedName))
        return *problem;
    std::optional<std::string> checkedNote;
    if (note)
    {
        auto checked = checkText (*note, versionFiles::maxNoteLength, false, "params.note");
        if (auto* problem = std::get_if<VersionFailure> (&checked))
            return *problem;
        checkedNote = std::get<std::optional<std::string>> (checked);
    }

    const auto numbers = versionFolderNumbers (projectFolder);
    const auto number = numbers.empty() ? 1u : numbers.back() + 1u;
    if (number > versionFiles::maxVersionNumber)
        return failure (VersionError::ioError,
                        "No version id left: ids have at most 9 digits and v" +
                            std::to_string (versionFiles::maxVersionNumber) + " exists",
                        versionsFolder (projectFolder));
    VersionInfo info;
    info.id = idFor (number);
    info.name = *std::get<std::optional<std::string>> (checkedName);
    info.note = checkedNote;
    info.timestamp = juce::Time::getCurrentTime().toISO8601 (true).toStdString();
    info.parent = project.versionLinks().current;
    info.automatic = automatic;

    const auto folder = versionsFolder (projectFolder).getChildFile (juce::String (info.id));
    if (const auto created = folder.createDirectory(); created.failed())
        return failure (VersionError::ioError,
                        "Cannot create the version folder: " + created.getErrorMessage().toStdString(), folder);

    const auto xml = model::flushedEditXml (project);
    const auto editFile = folder.getChildFile (versionFiles::editFileName);
    if (xml == nullptr || !writeXmlAtomically (editFile, *xml))
    {
        folder.deleteRecursively();
        return failure (VersionError::ioError, "Cannot write the version's Edit file", editFile);
    }

    // Written last: only a folder with its metadata counts as a version (listVersions).
    const auto metadataFile = folder.getChildFile (versionFiles::metadataFileName);
    if (!writeTextAtomically (metadataFile, metadataJson (info, model::formatVersionFor (*xml)).dump (2) + "\n"))
    {
        folder.deleteRecursively();
        return failure (VersionError::ioError, "Cannot write the version metadata", metadataFile);
    }

    const bool projectFileHoldsState = !project.savePoint().isDirty() && !liveChangesOpen;
    project.versionLinks().current = info.id;
    // T-080: the active A/B slot follows the state worked on in it.
    if (auto& ab = project.versionLinks().ab; ab && ab->active)
        (*ab->active == schema::ABSlot::a ? ab->a : ab->b) = info.id;
    project.savePoint().markVersioned (liveChangesOpen);
    if (projectFileHoldsState)
    {
        project.versionLinks().projectFile = info.id;
        // Best effort: head.json only lets a reopened project skip a redundant automatic version.
        juce::ignoreUnused (writeHead (projectFolder, info.id, true));
    }
    return info;
}

std::variant<std::unique_ptr<model::Project>, VersionFailure> loadVersion (tracktion::Engine& engine,
                                                                           model::Project& project, std::string_view id)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    const auto projectFolder = project.folder();
    if (projectFolder == juce::File{})
        return failure (VersionError::noPath, "The project has never been saved, so it has no versions");

    auto loaded = loadVersionForReading (engine, projectFolder, id);
    if (auto* problem = std::get_if<VersionFailure> (&loaded))
        return std::move (*problem);

    auto switched = std::move (std::get<std::unique_ptr<model::Project>> (loaded));
    switched->versionLinks() = model::VersionLinks{std::string (id), project.versionLinks().projectFile};
    switched->savePoint().markVersioned();
    if (project.versionLinks().projectFile != std::string (id))
        switched->savePoint().markUnsaved();
    return switched;
}

std::variant<std::unique_ptr<model::Project>, VersionFailure>
loadVersionForReading (tracktion::Engine& engine, const juce::File& projectFolder, std::string_view id)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    if (!versionExists (projectFolder, id))
        return VersionFailure{VersionError::versionNotFound, "No version with id \"" + std::string (id) + "\"",
                              std::string (id)};

    const auto editFile = versionsFolder (projectFolder)
                              .getChildFile (juce::String (std::string (id)))
                              .getChildFile (versionFiles::editFileName);
    auto loaded = model::loadProjectFromEditFile (engine, editFile, projectFolder);
    if (const auto* problem = std::get_if<model::ProjectFileFailure> (&loaded))
        return failure (VersionError::invalidVersion, problem->message, editFile);
    return std::move (std::get<std::unique_ptr<model::Project>> (loaded));
}

std::optional<VersionFailure> projectFileSaving (model::Project& project, const juce::File& folder)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    // Another folder (save as, first save) is never touched before saveProject has accepted it: it holds no
    // versions of its own (saveProject refuses a non-empty versions/), and projectFileSaved cleans up after.
    if (folder != project.folder())
        return std::nullopt;

    const auto head = headFile (folder);
    if (const auto& current = project.versionLinks().current)
    {
        if (!writeHead (folder, *current, false))
            return failure (VersionError::ioError, "Cannot invalidate the version head file", head);
        return std::nullopt;
    }
    if (head.existsAsFile() && !head.deleteFile())
        return failure (VersionError::ioError, "Cannot remove the version head file", head);
    return std::nullopt;
}

std::optional<VersionFailure> projectFileSaved (model::Project& project, bool folderChanged)
{
    auto& links = project.versionLinks();
    if (folderChanged)
    {
        // Versions stay in the folder they were saved in; the new folder has none of them.
        links = {};
        project.savePoint().markUnversioned();
    }

    const auto projectFolder = project.folder();
    if (!links.current)
    {
        links.projectFile.reset();
        if (const auto head = headFile (projectFolder); head.existsAsFile() && !head.deleteFile())
            return failure (VersionError::ioError, "Cannot remove the stale version head file", head);
        return std::nullopt;
    }

    const bool isCurrent = !project.savePoint().hasUnversionedChanges();
    links.projectFile = isCurrent ? links.current : std::nullopt;
    if (!writeHead (projectFolder, *links.current, isCurrent))
        return failure (VersionError::ioError, "Cannot write the version head file", headFile (projectFolder));
    return std::nullopt;
}

void projectFileOpened (model::Project& project)
{
    const auto projectFolder = project.folder();
    const auto head = readJsonObject (headFile (projectFolder));
    if (!head)
        return;

    const auto current = optionalString (*head, "current");
    if (!current || !versionExists (projectFolder, *current))
        return;

    project.versionLinks().current = current;
    const auto isCurrent = head->find ("projectFileIsCurrent");
    if (isCurrent == head->end() || !isCurrent->is_boolean() || !isCurrent->get<bool>())
        return;

    // Trust the claim only for the exact bytes it was made about (a stale head must not hide unversioned work).
    const auto recordedHash = optionalString (*head, "projectFileSha256");
    if (recordedHash && recordedHash == projectFileHash (projectFolder))
    {
        project.versionLinks().projectFile = current;
        project.savePoint().markVersioned();
    }
}
} // namespace vibe::versioning
