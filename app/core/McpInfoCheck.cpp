#include "vibe/app/McpInfoCheck.h"

namespace vibe::app
{
juce::File appRootFolder (const juce::File& executable)
{
    const auto folder = executable.getParentDirectory();
    const auto contents = folder.getParentDirectory();
    const auto bundle = contents.getParentDirectory();
    if (folder.getFileName() == "MacOS" && contents.getFileName() == "Contents" &&
        bundle.getFileExtension().equalsIgnoreCase (".app"))
        return bundle;
    return folder;
}

McpInfoCheck checkBundledMcpServer (const nlohmann::json& mcpInfo, const juce::File& appRoot)
{
    const auto root = appRoot.getFullPathName().toStdString();
    const auto path = mcpInfo.find ("mcpServerPath");
    if (path == mcpInfo.end() || !path->is_string() || path->get<std::string>().empty())
    {
        const auto hint = mcpInfo.find ("mcpServerHint");
        return {false, "app.getMcpInfo reports no mcpServerPath (hint: " +
                           (hint != mcpInfo.end() && hint->is_string() ? hint->get<std::string>() : "none") + ")"};
    }

    const auto& pathText = path->get<std::string>();
    if (!juce::File::isAbsolutePath (pathText))
        return {false, "app.getMcpInfo mcpServerPath is not absolute: " + pathText};
    const juce::File entry (pathText);
    if (!entry.existsAsFile())
        return {false, "app.getMcpInfo mcpServerPath does not exist: " + pathText};
    if (!entry.isAChildOf (appRoot))
        return {false, "app.getMcpInfo mcpServerPath " + pathText + " is not inside the app folder " + root};
    return {true, "MCP server bundled with the app: mcpServerPath " + pathText + " (inside " + root + ")"};
}
} // namespace vibe::app
