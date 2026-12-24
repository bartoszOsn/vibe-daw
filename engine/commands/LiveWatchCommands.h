#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers live.watch and live.unwatch, whose data goes out through rpc::RpcServer (live.data), and live.getData
    (T-127). */
void registerLiveWatchCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
