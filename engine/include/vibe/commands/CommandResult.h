#pragma once

#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace vibe::commands
{
/** Machine-readable error codes of command results (wire format: snake_case, see toString()). */
enum class ErrorCode
{
    unknownCommand, ///< "unknown_command": no command with this name exists
    invalidParams,  ///< "invalid_params": params do not match the schema or are semantically invalid
    noProject,      ///< "no_project": the command needs an open project and there is none
    notImplemented, ///< "not_implemented": the command is in the schema but has no handler yet
    internalError,  ///< "internal_error": unexpected failure inside the engine
};

/** Wire name of an error code, e.g. "unknown_command". */
[[nodiscard]] std::string_view toString (ErrorCode code) noexcept;

/** Structured error of a failed command. */
struct CommandError
{
    ErrorCode code = ErrorCode::internalError;
    std::string message;
    /** Optional details (null when absent), e.g. {"path": "params.tempoBpm"} for invalid_params. */
    nlohmann::json data;
};

/** Outcome of CommandDispatcher::dispatch: either a result value (JSON) or a CommandError. */
class CommandResult final
{
public:
    [[nodiscard]] static CommandResult success (nlohmann::json value) { return CommandResult (std::move (value)); }
    [[nodiscard]] static CommandResult failure (CommandError error) { return CommandResult (std::move (error)); }
    [[nodiscard]] static CommandResult failure (ErrorCode code, std::string message, nlohmann::json data = {})
    {
        return failure (CommandError{code, std::move (message), std::move (data)});
    }

    [[nodiscard]] bool ok() const noexcept { return std::holds_alternative<nlohmann::json> (outcome); }

    /** The result value. Precondition: ok(). */
    [[nodiscard]] const nlohmann::json& value() const { return std::get<nlohmann::json> (outcome); }

    /** The error. Precondition: !ok(). */
    [[nodiscard]] const CommandError& error() const { return std::get<CommandError> (outcome); }

    /** {"ok": true, "result": ...} or {"ok": false, "error": {"code", "message", "data"?}}. */
    [[nodiscard]] nlohmann::json toJson() const;

private:
    explicit CommandResult (nlohmann::json value)
        : outcome (std::move (value))
    {
    }
    explicit CommandResult (CommandError error)
        : outcome (std::move (error))
    {
    }

    std::variant<nlohmann::json, CommandError> outcome;
};

/**
    Thrown by command handlers to report an expected failure (e.g. invalid params that the schema
    cannot express). CommandDispatcher::dispatch converts it into a structured error result; it never
    reaches dispatch callers.
*/
class CommandFailure : public std::runtime_error
{
public:
    CommandFailure (ErrorCode errorCode, const std::string& message, nlohmann::json errorData = {})
        : std::runtime_error (message)
        , code (errorCode)
        , data (std::move (errorData))
    {
    }

    ErrorCode code;
    nlohmann::json data;
};
} // namespace vibe::commands
