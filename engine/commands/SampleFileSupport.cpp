#include "SampleFileSupport.h"

#include "vibe/model/ProjectFile.h"

namespace vibe::commands
{
namespace
{
constexpr const char* filePathParam = "params.filePath";

CommandFailure invalidPath (const std::string& param, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, param + ": " + reason, nlohmann::json{{"path", param}});
}
} // namespace

juce::File requireAbsolutePath (const std::string& path, const std::string& param)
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

samples::FileRequest requireReadableFile (CommandContext& context, const std::string& path)
{
    samples::FileRequest request;
    request.file = requireAbsolutePath (path, filePathParam);
    if (context.accessLevel() == AccessLevel::full)
        return request;
    // Refused without a look at the disk, so the answer does not tell whether the file exists.
    if (!context.sampleLibrary().contains (request.file))
        failToRead ({samples::ReadFailure::Kind::notAllowed,
                     "This read-only connection may only read files in the user's sample folders "
                     "(samples.getFolders), and this one is not in them: " +
                         path},
                    request.file);
    request.onlyInside = context.sampleLibrary().folderList();
    return request;
}

void failToRead (const samples::ReadFailure& failure, const juce::File& file)
{
    using Kind = samples::ReadFailure::Kind;
    if (failure.kind == Kind::unsupported)
        throw invalidPath (filePathParam, failure.message);
    const auto code = failure.kind == Kind::notFound     ? ErrorCode::notFound
                      : failure.kind == Kind::notAllowed ? ErrorCode::permissionDenied
                                                         : ErrorCode::ioError;
    throw CommandFailure (code, failure.message, nlohmann::json{{"path", file.getFullPathName().toStdString()}});
}
} // namespace vibe::commands
