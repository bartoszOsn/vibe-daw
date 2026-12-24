#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers live.watch and live.unwatch (T-127). The data goes out through rpc::RpcServer (live.data). */
void registerLiveWatchCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
