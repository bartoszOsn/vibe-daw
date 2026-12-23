#include "PluginCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/plugins/PluginCatalogue.h"

#include <algorithm>
#include <string>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

#if JUCE_WINDOWS
constexpr const char* absolutePathHint = "(X:\\... or \\\\server\\share\\...; '~' is not expanded)";
#else
constexpr const char* absolutePathHint = "(starting with /; '~' is not expanded)";
#endif

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

/** The explicit scan roots: every path absolute and existing, checked before anything is scanned. */
std::vector<juce::File> rootsFromParams (const std::vector<std::string>& paths)
{
    std::vector<juce::File> roots;
    for (std::size_t i = 0; i < paths.size(); ++i)
    {
        const auto& path = paths[i];
        const auto param = "params.paths[" + std::to_string (i) + "]";
        if (path.empty() || path.find ('\0') != std::string::npos)
            throw invalidParam (param, "must be a non-empty absolute path");
        // absolutePathProblem() words its message for project folders, so only its verdict is used here.
        if (model::absolutePathProblem (path))
            throw invalidParam (param, std::string ("must be an absolute path ") + absolutePathHint + ": " + path);

        const juce::File root (juce::String::fromUTF8 (path.data(), static_cast<int> (path.size())));
        // A whole drive would be searched recursively, on the message thread, and remembered for every later scan.
        if (root.getParentDirectory() == root)
            throw invalidParam (param, "must not be a filesystem root: " + path);
        if (!root.exists())
            throw CommandFailure (ErrorCode::notFound, "No such folder or file: " + path,
                                  nlohmann::json{{"path", root.getFullPathName().toStdString()}});
        if (std::find (roots.begin(), roots.end(), root) == roots.end())
            roots.push_back (root);
    }
    return roots;
}

/** Roots of a scan without paths: the standard VST3 folders and the remembered ones that exist (`roots`); the
    remembered ones that no longer exist (`vanished`), whose catalogue entries are removed. */
struct DefaultRoots
{
    std::vector<juce::File> roots;
    std::vector<juce::File> vanished;
};

DefaultRoots defaultRoots (tracktion::Engine& engine)
{
    DefaultRoots result;
    auto candidates = plugins::defaultVst3Folders();
    const auto remembered = plugins::searchPaths (engine);
    candidates.insert (candidates.end(), remembered.begin(), remembered.end());
    for (const auto& candidate : candidates)
        if (candidate.exists() && std::find (result.roots.begin(), result.roots.end(), candidate) == result.roots.end())
            result.roots.push_back (candidate);
    for (const auto& folder : remembered)
        if (!folder.exists())
            result.vanished.push_back (folder);
    return result;
}
} // namespace

void registerPluginCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::PluginsList> (
        [] (CommandContext& context, const schema::PluginsListParams&)
        { return schema::PluginsListResult{plugins::listPlugins (context.engine())}; }, ProjectRequirement::none);

    dispatcher.registerHandler<sc::PluginsScan> (
        [] (CommandContext& context, const schema::PluginsScanParams& params)
        {
            if (params.paths.has_value())
                return plugins::scan (context.engine(), rootsFromParams (*params.paths), true, context.pluginScanner());
            const auto roots = defaultRoots (context.engine());
            return plugins::scan (context.engine(), roots.roots, false, context.pluginScanner(), roots.vanished);
        },
        ProjectRequirement::none);
}
} // namespace vibe::commands
