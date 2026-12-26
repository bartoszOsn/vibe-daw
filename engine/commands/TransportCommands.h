#pragma once

#include "vibe/model/Project.h"

#include <string_view>

namespace vibe::commands
{
class CommandDispatcher;

/** The transport state transport.get returns for `project` (incl. the A/B pair, T-080). First restarts playback
    that Tracktion stopped on its own (PlaybackController), so `playing` (the real play-head state) has no gap while
    Tracktion rebuilds its playback graph. */
[[nodiscard]] schema::TransportState currentTransportState (model::Project& project);

/** T-073: true for the commands that finish a recording in progress (model::Recorder::finishTake, one undo step of
    its own) before they run, because they would make Tracktion end it (see schema/commands/transport.record.json). */
[[nodiscard]] bool commandEndsRecording (std::string_view command) noexcept;

/** T-073: commandEndsRecording (command), and also track.delete of a recorded track and an edit.batch with a command
    that ends the recording (including such a track.delete, or one whose trackId is a reference, T-212). */
[[nodiscard]] bool commandEndsRecording (std::string_view command, const nlohmann::json& params,
                                         const model::Recorder& recorder);

/** Registers the handlers of the transport.* commands (transport.get, transport.play, transport.pause,
    transport.stop, transport.setPosition, transport.setTempo, transport.setTimeSignature, transport.setLoop). See
    schema/commands/transport.*.json for their semantics. */
void registerTransportCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
