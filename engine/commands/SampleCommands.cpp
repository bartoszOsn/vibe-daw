#include "SampleCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/samples/SampleLibrary.h"

#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

CommandFailure invalidPath (const std::string& param, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, param + ": " + reason, nlohmann::json{{"path", param}});
}

/** The absolute path in `param`. Only its syntax is checked: a look at the disk could block on a network drive. */
juce::File absolutePath (const std::string& path, const std::string& param)
{
    if (path.empty() || path.find ('\0') != std::string::npos)
        throw invalidPath (param, "must be a non-empty absolute path");
    // absolutePathProblem() words its message for project folders, so only its verdict is used here.
    if (model::absolutePathProblem (path))
        throw invalidPath (param, "must be an absolute path ('~' is not expanded): " + path);
    auto text = juce::String::fromUTF8 (path.data(), static_cast<int> (path.size()));
    // juce::File keeps some "." and ".." segments (e.g. a last one), so "<sample folder>/.." would look like a path
    // inside it and "<sample folder>/." like another folder.
    const auto segments = juce::StringArray::fromTokens (text, juce::File::getSeparatorString() + "/", {});
    if (segments.contains ("..") || segments.contains ("."))
        throw invalidPath (param, "must not contain \".\" or \"..\" as a folder: " + path);
#if !JUCE_WINDOWS // there "\\\\" starts a network path; here juce::File would keep "//a" apart from "/a"
    text = "/" + text.trimCharactersAtStart ("/");
#endif
    return juce::File (text);
}

CommandFailure folderNotFound (const juce::File& folder, const std::string& reason)
{
    const auto path = folder.getFullPathName().toStdString();
    return CommandFailure (ErrorCode::notFound, reason + ": " + path, nlohmann::json{{"path", path}});
}

juce::File sampleFolder (CommandContext& context, const std::string& path)
{
    const auto folder = absolutePath (path, "params.path");
    if (!context.sampleLibrary().hasFolder (folder))
        throw folderNotFound (folder, "Not one of the user's sample folders (see samples.getFolders)");
    return folder;
}

juce::File insideSampleFolders (CommandContext& context, const std::string& path, const std::string& param)
{
    const auto folder = absolutePath (path, param);
    if (!context.sampleLibrary().contains (folder))
        throw folderNotFound (folder, "Not in the user's sample folders (see samples.getFolders)");
    return folder;
}

CommandFailure notStored()
{
    return CommandFailure (ErrorCode::ioError, "Cannot store the sample folders in the engine settings");
}
} // namespace

void registerSampleCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::SamplesGetFolders> (
        [] (CommandContext& context, const schema::SamplesGetFoldersParams&)
        { return context.sampleLibrary().folders(); }, ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesAddFolder> (
        [] (CommandContext& context, const schema::SamplesAddFolderParams& params)
        {
            auto& library = context.sampleLibrary();
            const auto folder = absolutePath (params.path, "params.path");
#if !JUCE_WINDOWS // a Windows drive ("D:\") may hold nothing but samples
            if (folder.getParentDirectory() == folder)
                throw invalidPath ("params.path", "must not be the root of the file system");
#endif
            if (!library.hasFolder (folder))
            {
                if (library.numFolders() >= samples::maxSampleFolders)
                    throw CommandFailure (ErrorCode::limitExceeded, "At most " +
                                                                        std::to_string (samples::maxSampleFolders) +
                                                                        " sample folders can be added");
                if (!library.add (folder))
                    throw notStored();
            }
            return library.folders();
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesRemoveFolder> (
        [] (CommandContext& context, const schema::SamplesRemoveFolderParams& params)
        {
            const auto folder = sampleFolder (context, params.path);
            if (!context.sampleLibrary().remove (folder))
                throw notStored();
            return context.sampleLibrary().folders();
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesRescan> (
        [] (CommandContext& context, const schema::SamplesRescanParams& params)
        {
            std::optional<juce::File> folder;
            if (params.path)
                folder = sampleFolder (context, *params.path);
            context.sampleLibrary().rescan (folder);
            return context.sampleLibrary().folders();
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesListSubfolders> (
        [] (CommandContext& context, const schema::SamplesListSubfoldersParams& params)
        { return context.sampleLibrary().subfolders (insideSampleFolders (context, params.path, "params.path")); },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesSearch> (
        [] (CommandContext& context, const schema::SamplesSearchParams& params)
        {
            samples::SampleLibrary::Query query;
            query.text = params.query.value_or (std::string());
            if (params.folder)
                query.folder = insideSampleFolders (context, *params.folder, "params.folder");
            query.recursive = params.recursive.value_or (true);
            // The schema bounds both (offset >= 0, limit 1..500).
            if (params.offset)
                query.offset = static_cast<std::size_t> (*params.offset);
            if (params.limit)
                query.limit = static_cast<std::size_t> (*params.limit);
            return context.sampleLibrary().search (query);
        },
        ProjectRequirement::none);
}
} // namespace vibe::commands
