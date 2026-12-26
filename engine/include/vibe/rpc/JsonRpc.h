#pragma once

#include "vibe/commands/CommandDispatcher.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace vibe::rpc
{
/**
    JSON-RPC 2.0 layer over the command dispatcher (no sockets; used by RpcServer and unit tests).

    - `method` is the command name, `params` an object (by-name) or absent. Positional (array) params
      are rejected by the dispatcher as invalid params.
    - A request without an `id` member is a notification: the command runs, nothing is returned (not even
      an error).
    - Batch requests (a top-level JSON array) are not supported and answered with a single
      invalid-request error (id null). Clients send one request per WebSocket message.

    Error codes:
    | code   | when                                                                  |
    |--------|-----------------------------------------------------------------------|
    | -32700 | message is not valid JSON                                             |
    | -32600 | not a JSON-RPC 2.0 request object, or a batch                         |
    | -32601 | dispatcher `unknown_command`                                          |
    | -32602 | dispatcher `invalid_params`                                           |
    | -32603 | dispatcher `internal_error`                                           |
    | -32001 | dispatcher `no_project`                                               |
    | -32002 | dispatcher `not_implemented`                                          |
    | -32003 | dispatcher `no_path`                                                  |
    | -32004 | dispatcher `not_found`                                                |
    | -32005 | dispatcher `invalid_project`                                          |
    | -32006 | dispatcher `io_error`                                                 |
    | -32007 | dispatcher `track_not_found`                                          |
    | -32008 | dispatcher `clip_not_found`                                           |
    | -32009 | dispatcher `note_not_found`                                           |
    | -32010 | dispatcher `limit_exceeded`                                           |
    | -32011 | dispatcher `clip_overlap`                                             |
    | -32012 | dispatcher `permission_denied` (T-024, read-only connection)          |
    | -32013 | dispatcher `device_not_found` (T-040)                                 |
    | -32014 | dispatcher `not_supported` (T-044, e.g. editor windows when headless) |
    | -32015 | dispatcher `version_not_found` (T-079)                                |
    | -32016 | dispatcher `ab_not_set` (T-080, version.toggleAB without a pair)      |
    | -32017 | dispatcher `still_stretching` (T-132, warped audio is not ready)       |
    | -32018 | dispatcher `project_changed` (T-132, while the request waited)        |
    | -32019 | dispatcher `still_detecting` (T-133, the tempo of a file)             |
    Every command error carries `error.data.code` = the dispatcher code string (e.g. "invalid_params")
    plus the dispatcher's error data fields (e.g. `path`).
*/
namespace errorCodes
{
inline constexpr int parseError = -32700;
inline constexpr int invalidRequest = -32600;
inline constexpr int methodNotFound = -32601;
inline constexpr int invalidParams = -32602;
inline constexpr int internalError = -32603;
inline constexpr int noProject = -32001;
inline constexpr int notImplemented = -32002;
inline constexpr int noPath = -32003;
inline constexpr int notFound = -32004;
inline constexpr int invalidProject = -32005;
inline constexpr int ioError = -32006;
inline constexpr int trackNotFound = -32007;
inline constexpr int clipNotFound = -32008;
inline constexpr int noteNotFound = -32009;
inline constexpr int limitExceeded = -32010;
inline constexpr int clipOverlap = -32011;
inline constexpr int permissionDenied = -32012; // T-024
inline constexpr int deviceNotFound = -32013;   // T-040
inline constexpr int notSupported = -32014;     // T-044
inline constexpr int versionNotFound = -32015;  // T-079
inline constexpr int abNotSet = -32016;         // T-080
inline constexpr int stillStretching = -32017;  // T-132
inline constexpr int projectChanged = -32018;   // T-132
inline constexpr int stillDetecting = -32019;   // T-133
} // namespace errorCodes

/** JSON-RPC error code of a dispatcher error code (see table above). */
[[nodiscard]] int toJsonRpcErrorCode (commands::ErrorCode code) noexcept;

/** Result of handling one incoming WebSocket text message. */
struct JsonRpcOutcome
{
    /** Serialized response; empty for notifications (requests without id). */
    std::optional<std::string> response;
    /** The command that ran, if the message was a valid request. */
    std::string method;
    /** True if a command with `mutates` succeeded (the caller broadcasts project.changed). */
    bool projectChanged = false;
    /** T-213: the command goes on in the background; its outcome comes later (Background::done). */
    bool runsOn = false;
};

/** T-213: for a command with a long part (CommandDispatcher::runsInBackground): who asks, and who gets the outcome, on
    the message thread. */
struct Background
{
    std::uint64_t owner = 0;
    std::function<void (JsonRpcOutcome)> done;
};

/** T-207: when a request runs. */
enum class Turn
{
    own,           ///< between commands (CommandDispatcher::dispatch)
    duringCommand, ///< while another command is interrupted (CommandDispatcher::dispatchDuringCommand)
};

/** Parses one JSON-RPC message, runs the command and builds the response. Never throws.
    `access` is the sending connection's access level (T-024): on a read connection mutating commands fail
    with `permission_denied` (-32012). Message thread only (calls CommandDispatcher::dispatch). `background`: a command
    with a long part only starts here (T-213); without it, it runs to its end. */
[[nodiscard]] JsonRpcOutcome handleJsonRpcMessage (std::string_view message, commands::CommandDispatcher& dispatcher,
                                                   commands::AccessLevel access = commands::AccessLevel::full,
                                                   Turn turn = Turn::own,
                                                   const Background* background = nullptr) noexcept;

/**
    Builds the `project.changed` notification (schema/notifications/project.changed.json) after `cause`
    changed the project: `version`, `reason` if the engine changed it on its own (T-110) and, if a project is open,
    the `project.get` snapshot (during a command: the one from before it, T-207). Never throws; returns an empty string
    only if serialization fails. Message thread only.
*/
[[nodiscard]] std::string
makeProjectChangedNotification (commands::CommandDispatcher& dispatcher, std::string_view cause, std::uint64_t version,
                                const std::optional<schema::ProjectChangeReason>& reason = std::nullopt) noexcept;

/** Builds the `transport.buttonRefused` notification (schema/notifications/transport.buttonRefused.json, T-190). Never
    throws; returns an empty string if serialization fails. */
[[nodiscard]] std::string makeButtonRefusedNotification (std::string_view command,
                                                         const commands::CommandError& error) noexcept;

/**
    Builds the `mixer.meters` notification (schema/notifications/mixer.meters.json, T-050) with the current meters of
    the open project. Never throws; returns an empty string if no project is open or serialization fails. Message
    thread only. Reads the meters directly (not through CommandDispatcher::dispatch), so a periodic notification
    never runs as a command between two client commands.
*/
[[nodiscard]] std::string makeMixerMetersNotification (commands::CommandDispatcher& dispatcher) noexcept;

/**
    Builds the `transport.recordingProgress` notification (schema/notifications/transport.recordingProgress.json,
    T-073) while the open project records. Never throws; returns an empty string if nothing is being recorded or
    serialization fails. Message thread only; reads the recorder directly, like makeMixerMetersNotification.
*/
[[nodiscard]] std::string makeRecordingProgressNotification (commands::CommandDispatcher& dispatcher) noexcept;

/** Builds the `live.data` notification (schema/notifications/live.data.json, T-127). Never throws; returns an empty
   string if serialization fails. */
[[nodiscard]] std::string makeLiveDataNotification (const schema::LiveDataParams& params) noexcept;

/** Builds the `live.ended` notification (schema/notifications/live.ended.json, T-127). Never throws; returns an empty
    string if serialization fails. */
[[nodiscard]] std::string makeLiveEndedNotification (const model::LiveTarget& target) noexcept;

/** Builds the `samples.previewEnded` notification (schema/notifications/samples.previewEnded.json, T-149). Never
   throws; returns an empty string if serialization fails. */
[[nodiscard]] std::string makePreviewEndedNotification (const samples::PreviewPlayer::Ended& ended) noexcept;

/** Serializes a JSON value for the wire; invalid UTF-8 is replaced instead of throwing. */
[[nodiscard]] std::string serialize (const nlohmann::json& value);
} // namespace vibe::rpc
