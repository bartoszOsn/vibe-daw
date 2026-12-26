#include "vibe/rpc/JsonRpc.h"

#include "vibe/EngineHost.h"
#include "vibe/model/Meters.h"
#include "vibe/schema/Commands.h"

namespace vibe::rpc
{
namespace
{
using nlohmann::json;

json errorResponse (const json& id, int code, std::string_view message, json data = nullptr)
{
    json error{{"code", code}, {"message", std::string (message)}};
    if (!data.is_null())
        error["data"] = std::move (data);
    return json{{"jsonrpc", "2.0"}, {"error", std::move (error)}, {"id", id}};
}

/** error.data for a dispatcher error: {"code": "<dispatcher code>", ...dispatcher data}. */
json commandErrorData (const commands::CommandError& error)
{
    json data = json::object();
    if (error.data.is_object())
        data = error.data;
    else if (!error.data.is_null())
        data["details"] = error.data;
    data["code"] = std::string (commands::toString (error.code));
    return data;
}

bool isValidId (const json& id) noexcept
{
    return id.is_string() || id.is_number() || id.is_null();
}

JsonRpcOutcome process (std::string_view message, commands::CommandDispatcher& dispatcher, commands::AccessLevel access,
                        Turn turn, const Background* background)
{
    JsonRpcOutcome outcome;

    json request = json::parse (message, nullptr, false);
    if (request.is_discarded())
    {
        outcome.response = serialize (errorResponse (nullptr, errorCodes::parseError, "Parse error: invalid JSON"));
        return outcome;
    }

    if (request.is_array())
    {
        outcome.response = serialize (
            errorResponse (nullptr, errorCodes::invalidRequest,
                           "Invalid Request: batch requests are not supported; send one request per message"));
        return outcome;
    }

    if (!request.is_object())
    {
        outcome.response =
            serialize (errorResponse (nullptr, errorCodes::invalidRequest, "Invalid Request: expected a JSON object"));
        return outcome;
    }

    const auto idIt = request.find ("id");
    const bool isNotification = idIt == request.end();
    const json id = isNotification ? json (nullptr) : *idIt;

    const auto invalid = [&outcome] (const json& responseId, std::string_view why)
    {
        outcome.response = serialize (
            errorResponse (responseId, errorCodes::invalidRequest, std::string ("Invalid Request: ") += why));
        return outcome;
    };

    if (!isNotification && !isValidId (id))
        return invalid (nullptr, "id must be a string, number or null");

    if (const auto version = request.find ("jsonrpc"); version == request.end() || *version != "2.0")
        return invalid (id, "jsonrpc must be \"2.0\"");

    const auto methodIt = request.find ("method");
    if (methodIt == request.end() || !methodIt->is_string())
        return invalid (id, "method must be a string");

    const auto paramsIt = request.find ("params");
    if (paramsIt != request.end() && !paramsIt->is_object() && !paramsIt->is_array())
        return invalid (id, "params must be an object or an array");

    const auto method = methodIt->get<std::string>();
    const json params = paramsIt != request.end() ? *paramsIt : json (nullptr);

    const auto outcomeOf =
        [method, id, isNotification, mutates = dispatcher.isMutating (method)] (const commands::CommandResult& result)
    {
        JsonRpcOutcome done;
        done.method = method;
        done.projectChanged = result.ok() && mutates;
        if (isNotification)
            return done;
        if (result.ok())
        {
            done.response = serialize (json{{"jsonrpc", "2.0"}, {"result", result.value()}, {"id", id}});
            return done;
        }
        const auto& error = result.error();
        done.response =
            serialize (errorResponse (id, toJsonRpcErrorCode (error.code), error.message, commandErrorData (error)));
        return done;
    };

    if (background != nullptr && dispatcher.runsInBackground (method))
    {
        const auto notStarted = dispatcher.dispatchInBackground (
            method, params, access, background->owner,
            [outcomeOf, done = background->done] (const commands::CommandResult& result)
            { done (outcomeOf (result)); });
        if (notStarted)
            return outcomeOf (*notStarted);
        outcome.method = method;
        outcome.runsOn = true;
        return outcome;
    }
    return outcomeOf (turn == Turn::own ? dispatcher.dispatch (method, params, access)
                                        : dispatcher.dispatchDuringCommand (method, params, access));
}
} // namespace

int toJsonRpcErrorCode (commands::ErrorCode code) noexcept
{
    switch (code)
    {
    case commands::ErrorCode::unknownCommand:
        return errorCodes::methodNotFound;
    case commands::ErrorCode::invalidParams:
        return errorCodes::invalidParams;
    case commands::ErrorCode::internalError:
        return errorCodes::internalError;
    case commands::ErrorCode::noProject:
        return errorCodes::noProject;
    case commands::ErrorCode::notImplemented:
        return errorCodes::notImplemented;
    case commands::ErrorCode::noPath:
        return errorCodes::noPath;
    case commands::ErrorCode::notFound:
        return errorCodes::notFound;
    case commands::ErrorCode::invalidProject:
        return errorCodes::invalidProject;
    case commands::ErrorCode::ioError:
        return errorCodes::ioError;
    case commands::ErrorCode::trackNotFound:
        return errorCodes::trackNotFound;
    case commands::ErrorCode::limitExceeded:
        return errorCodes::limitExceeded;
    case commands::ErrorCode::clipNotFound:
        return errorCodes::clipNotFound;
    case commands::ErrorCode::noteNotFound:
        return errorCodes::noteNotFound;
    case commands::ErrorCode::clipOverlap:
        return errorCodes::clipOverlap;
    case commands::ErrorCode::permissionDenied: // T-024
        return errorCodes::permissionDenied;
    case commands::ErrorCode::deviceNotFound: // T-040
        return errorCodes::deviceNotFound;
    case commands::ErrorCode::notSupported: // T-044
        return errorCodes::notSupported;
    case commands::ErrorCode::versionNotFound: // T-079
        return errorCodes::versionNotFound;
    case commands::ErrorCode::abNotSet: // T-080
        return errorCodes::abNotSet;
    case commands::ErrorCode::stillStretching: // T-132
        return errorCodes::stillStretching;
    case commands::ErrorCode::projectChanged: // T-132
        return errorCodes::projectChanged;
    case commands::ErrorCode::stillDetecting: // T-133
        return errorCodes::stillDetecting;
    }
    return errorCodes::internalError;
}

std::string serialize (const nlohmann::json& value)
{
    return value.dump (-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

JsonRpcOutcome handleJsonRpcMessage (std::string_view message, commands::CommandDispatcher& dispatcher,
                                     commands::AccessLevel access, Turn turn, const Background* background) noexcept
{
    try
    {
        return process (message, dispatcher, access, turn, background);
    }
    catch (...)
    {
        // Only reachable on allocation failure or a bug in this file; the command (if any) already ran.
        JsonRpcOutcome outcome;
        try
        {
            outcome.response = serialize (errorResponse (nullptr, errorCodes::internalError, "Internal error"));
        }
        catch (...)
        {
        }
        return outcome;
    }
}

std::string makeProjectChangedNotification (commands::CommandDispatcher& dispatcher, std::string_view cause,
                                            std::uint64_t version,
                                            const std::optional<schema::ProjectChangeReason>& reason) noexcept
{
    try
    {
        schema::ProjectChangedParams params;
        params.cause = std::string (cause);
        params.version = static_cast<std::int64_t> (version);
        params.reason = reason;

        json message{{"jsonrpc", "2.0"},
                     {"method", std::string (schema::notifications::ProjectChanged::name)},
                     {"params", params}};
        if (const auto snapshot = dispatcher.projectSnapshot())
            message["params"]["project"] = *snapshot;
        return serialize (message);
    }
    catch (...)
    {
        return {};
    }
}

std::string makeButtonRefusedNotification (std::string_view command, const commands::CommandError& error) noexcept
{
    try
    {
        schema::TransportButtonRefusedParams params;
        params.command = std::string (command);
        params.code = std::string (commands::toString (error.code));
        params.message = error.message;
        if (error.data.is_object())
            if (const auto reason = error.data.find ("reason"); reason != error.data.end() && reason->is_string())
                params.reason = reason->get<std::string>();
        return serialize (json{{"jsonrpc", "2.0"},
                               {"method", std::string (schema::notifications::TransportButtonRefused::name)},
                               {"params", params}});
    }
    catch (...)
    {
        return {};
    }
}

std::string makeMixerMetersNotification (commands::CommandDispatcher& dispatcher) noexcept
{
    try
    {
        auto& context = dispatcher.context();
        auto* project = context.project();
        if (project == nullptr)
            return {};

        const schema::MixerMetersParams params =
            model::readMeters (project->edit(), masterOutputMeter (context.engine()));
        return serialize (json{{"jsonrpc", "2.0"},
                               {"method", std::string (schema::notifications::MixerMeters::name)},
                               {"params", params}});
    }
    catch (...)
    {
        return {};
    }
}

std::string makeRecordingProgressNotification (commands::CommandDispatcher& dispatcher) noexcept
{
    try
    {
        auto* project = dispatcher.context().project();
        if (project == nullptr)
            return {};
        const auto params = project->recorder().progress();
        if (!params)
            return {};
        return serialize (json{{"jsonrpc", "2.0"},
                               {"method", std::string (schema::notifications::TransportRecordingProgress::name)},
                               {"params", *params}});
    }
    catch (...)
    {
        return {};
    }
}

std::string makeLiveDataNotification (const schema::LiveDataParams& params) noexcept
{
    try
    {
        return serialize (json{
            {"jsonrpc", "2.0"}, {"method", std::string (schema::notifications::LiveData::name)}, {"params", params}});
    }
    catch (...)
    {
        return {};
    }
}

std::string makePreviewEndedNotification (const samples::PreviewPlayer::Ended& ended) noexcept
{
    try
    {
        using Reason = samples::PreviewPlayer::EndReason;
        schema::SamplesPreviewEndedParams params;
        params.previewId = ended.id;
        params.reason = ended.reason == Reason::finished        ? schema::PreviewEndReason::finished
                        : ended.reason == Reason::replaced      ? schema::PreviewEndReason::replaced
                        : ended.reason == Reason::deviceChanged ? schema::PreviewEndReason::deviceChanged
                        : ended.reason == Reason::failed        ? schema::PreviewEndReason::failed
                                                                : schema::PreviewEndReason::stopped;
        return serialize (json{{"jsonrpc", "2.0"},
                               {"method", std::string (schema::notifications::SamplesPreviewEnded::name)},
                               {"params", params}});
    }
    catch (...)
    {
        return {};
    }
}

std::string makeLiveEndedNotification (const model::LiveTarget& target) noexcept
{
    try
    {
        schema::LiveEndedParams params;
        if (target.kind == model::LiveTarget::Kind::device)
            params.deviceId = target.id;
        else
            params.trackId = target.id;
        return serialize (json{
            {"jsonrpc", "2.0"}, {"method", std::string (schema::notifications::LiveEnded::name)}, {"params", params}});
    }
    catch (...)
    {
        return {};
    }
}
} // namespace vibe::rpc
