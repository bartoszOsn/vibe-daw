#include "AppCommands.h"

#include "vibe/McpInfo.h"
#include "vibe/commands/CommandDispatcher.h"

#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

constexpr schema::McpInfoPlatform enginePlatform() noexcept
{
#if JUCE_WINDOWS
    return schema::McpInfoPlatform::windows;
#elif JUCE_MAC
    return schema::McpInfoPlatform::macos;
#else
    return schema::McpInfoPlatform::linux;
#endif
}
} // namespace

void registerAppCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::AppGetMcpInfo> (
        [] (CommandContext& context, const schema::AppGetMcpInfoParams&)
        {
            schema::AppGetMcpInfoResult result;
            result.serverName = "vibe-daw";
            result.nodeCommand = "node";
            result.platform = enginePlatform();
            if (const auto port = context.rpcPort(); port > 0)
                result.engineUrl = "ws://127.0.0.1:" + std::to_string (port);

            const auto location = findMcpServerEntry (context.mcpServerLookup());
            if (location.entry.has_value())
                result.mcpServerPath = location.entry->getFullPathName().toStdString();
            else
                result.mcpServerHint = location.hint;
            return result;
        },
        ProjectRequirement::none);
}
} // namespace vibe::commands
