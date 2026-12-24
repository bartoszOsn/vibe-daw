// T-007: JSON-RPC 2.0 layer (no sockets), connection policy and the `mutates` command flag.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/rpc/ConnectionPolicy.h"
#include "vibe/rpc/JsonRpc.h"

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandSpec;
using vibe::commands::ErrorCode;
using vibe::commands::ProjectRequirement;
namespace rpc = vibe::rpc;

namespace
{
/** Handles `message` and returns the parsed response (requires one). */
json respond (CommandDispatcher& dispatcher, const std::string& message)
{
    const auto outcome = rpc::handleJsonRpcMessage (message, dispatcher);
    INFO (message);
    REQUIRE (outcome.response.has_value());
    return json::parse (*outcome.response);
}

json request (const json& id, const std::string& method, const json& params = nullptr)
{
    json r{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}};
    if (!params.is_null())
        r["params"] = params;
    return r;
}

void requireError (const json& response, int code, const json& id)
{
    INFO (response.dump());
    CHECK (response.at ("jsonrpc") == "2.0");
    CHECK (response.at ("id") == id);
    CHECK_FALSE (response.contains ("result"));
    CHECK (response.at ("error").at ("code") == code);
    CHECK (response.at ("error").at ("message").is_string());
}
} // namespace

TEST_CASE ("T-007 AC1 project.get over JSON-RPC returns a valid result", "[rpc]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    REQUIRE (dispatcher.dispatch ("project.new").ok());

    const auto response = respond (dispatcher, request (7, "project.get").dump());
    INFO (response.dump());
    CHECK (response.size() == 3);
    CHECK (response.at ("jsonrpc") == "2.0");
    CHECK (response.at ("id") == 7);
    CHECK (response.at ("result") == dispatcher.dispatch ("project.get").value());

    // String and null ids are echoed.
    CHECK (respond (dispatcher, request ("a-1", "project.get").dump()).at ("id") == "a-1");
    CHECK (respond (dispatcher, request (nullptr, "project.get").dump()).at ("id").is_null());
}

TEST_CASE ("T-007 JSON-RPC protocol errors", "[rpc]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    SECTION ("parse error")
    {
        requireError (respond (dispatcher, "{\"jsonrpc\": "), rpc::errorCodes::parseError, nullptr);
    }
    SECTION ("batches are rejected as invalid requests")
    {
        requireError (respond (dispatcher, json::array ({request (1, "project.get")}).dump()),
                      rpc::errorCodes::invalidRequest, nullptr);
        requireError (respond (dispatcher, "[]"), rpc::errorCodes::invalidRequest, nullptr);
    }
    SECTION ("invalid request objects")
    {
        requireError (respond (dispatcher, "42"), rpc::errorCodes::invalidRequest, nullptr);
        requireError (respond (dispatcher, R"({"id": 1, "method": "project.get"})"), rpc::errorCodes::invalidRequest,
                      1);
        requireError (respond (dispatcher, R"({"jsonrpc": "1.0", "id": 1, "method": "project.get"})"),
                      rpc::errorCodes::invalidRequest, 1);
        requireError (respond (dispatcher, R"({"jsonrpc": "2.0", "id": 2})"), rpc::errorCodes::invalidRequest, 2);
        requireError (respond (dispatcher, R"({"jsonrpc": "2.0", "id": 3, "method": 5})"),
                      rpc::errorCodes::invalidRequest, 3);
        requireError (respond (dispatcher, R"({"jsonrpc": "2.0", "id": {}, "method": "project.get"})"),
                      rpc::errorCodes::invalidRequest, nullptr);
        requireError (respond (dispatcher, R"({"jsonrpc": "2.0", "id": 4, "method": "project.get", "params": 1})"),
                      rpc::errorCodes::invalidRequest, 4);
    }
    SECTION ("dispatcher errors map to JSON-RPC codes with data.code")
    {
        auto response = respond (dispatcher, request (1, "no.such").dump());
        requireError (response, rpc::errorCodes::methodNotFound, 1);
        CHECK (response["error"]["data"]["code"] == "unknown_command");
        CHECK (response["error"]["data"]["method"] == "no.such");

        response = respond (dispatcher, request (2, "project.get").dump());
        requireError (response, rpc::errorCodes::noProject, 2);
        CHECK (response["error"]["data"]["code"] == "no_project");

        response = respond (dispatcher, request (3, "project.new", json{{"tempoBpm", 5}}).dump());
        requireError (response, rpc::errorCodes::invalidParams, 3);
        CHECK (response["error"]["data"]["code"] == "invalid_params");
        CHECK (response["error"]["data"]["path"] == "params.tempoBpm");

        response = respond (dispatcher, request (4, "project.new", json::array ({120})).dump());
        requireError (response, rpc::errorCodes::invalidParams, 4);

        REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.boom", false, ProjectRequirement::none},
                                                   [] (auto&, const json&) -> json
                                                   { throw std::runtime_error ("boom"); }));
        response = respond (dispatcher, request (5, "test.boom").dump());
        requireError (response, rpc::errorCodes::internalError, 5);
        CHECK (response["error"]["data"]["code"] == "internal_error");
    }
    SECTION ("every dispatcher error code has a JSON-RPC code")
    {
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::unknownCommand) == -32601);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::invalidParams) == -32602);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::internalError) == -32603);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::noProject) == -32001);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::notImplemented) == -32002);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::noPath) == -32003);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::notFound) == -32004);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::invalidProject) == -32005);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::ioError) == -32006);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::trackNotFound) == -32007);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::limitExceeded) == -32010);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::clipNotFound) == -32008);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::noteNotFound) == -32009);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::clipOverlap) == -32011);
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::deviceNotFound) == -32013); // T-040
        CHECK (vibe::commands::toString (ErrorCode::deviceNotFound) == "device_not_found");
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::notSupported) == -32014); // T-044
        CHECK (vibe::commands::toString (ErrorCode::notSupported) == "not_supported");
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::versionNotFound) == -32015); // T-079
        CHECK (vibe::commands::toString (ErrorCode::versionNotFound) == "version_not_found");
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::abNotSet) == -32016); // T-080
        CHECK (vibe::commands::toString (ErrorCode::abNotSet) == "ab_not_set");
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::stillStretching) == -32017); // T-132
        CHECK (vibe::commands::toString (ErrorCode::stillStretching) == "still_stretching");
        CHECK (rpc::toJsonRpcErrorCode (ErrorCode::projectChanged) == -32018); // T-132
        CHECK (vibe::commands::toString (ErrorCode::projectChanged) == "project_changed");
    }
}

TEST_CASE ("T-007 JSON-RPC notifications run the command but get no response", "[rpc]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    auto outcome = rpc::handleJsonRpcMessage (
        R"({"jsonrpc": "2.0", "method": "project.new", "params": {"tempoBpm": 99}})", dispatcher);
    CHECK_FALSE (outcome.response.has_value());
    CHECK (outcome.projectChanged);
    CHECK (dispatcher.dispatch ("project.get").value().at ("tempoBpm") == 99.0);

    outcome = rpc::handleJsonRpcMessage (R"({"jsonrpc": "2.0", "method": "no.such"})", dispatcher);
    CHECK_FALSE (outcome.response.has_value());
    CHECK_FALSE (outcome.projectChanged);
}

TEST_CASE ("T-007 AC3 only successful mutating commands report a project change", "[rpc]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    const auto changed = [&dispatcher] (const json& message)
    { return rpc::handleJsonRpcMessage (message.dump(), dispatcher).projectChanged; };

    CHECK (changed (request (1, "project.new")));
    CHECK_FALSE (changed (request (2, "project.get")));
    CHECK_FALSE (changed (request (3, "project.new", json{{"tempoBpm", 5}}))); // failed
    CHECK (changed (request (4, "edit.undo")));
    CHECK (changed (request (5, "edit.redo")));

    // Undoable commands always mutate, even if registered without the flag.
    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.undoable", true},
                                               [] (auto&, const json&) { return json::object(); }));
    CHECK (dispatcher.isMutating ("test.undoable"));
    CHECK (changed (request (6, "test.undoable")));
    CHECK_FALSE (dispatcher.isMutating ("no.such"));
}

TEST_CASE ("T-007 schema: every undoable command is mutating; queries are not", "[rpc][schema]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    for (const auto& info : vibe::schema::commandRegistry)
    {
        INFO (info.name);
        if (info.undoable)
            CHECK (info.mutates);
        CHECK (dispatcher.isMutating (info.name) == info.mutates);
    }
    CHECK_FALSE (dispatcher.isMutating ("project.get"));
    CHECK (dispatcher.isMutating ("project.new"));
    CHECK (dispatcher.isMutating ("edit.undo"));
    CHECK (dispatcher.isMutating ("edit.redo"));
}

TEST_CASE ("T-007 AC3 project.changed notification format", "[rpc]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    SECTION ("without a project")
    {
        const auto n = json::parse (rpc::makeProjectChangedNotification (dispatcher, "test.cause", 1));
        CHECK (n == json{{"jsonrpc", "2.0"},
                         {"method", "project.changed"},
                         {"params", {{"cause", "test.cause"}, {"version", 1}}}});
    }
    SECTION ("with a project: snapshot equals project.get")
    {
        REQUIRE (dispatcher.dispatch ("project.new", json{{"tempoBpm", 140}}).ok());
        const auto n = json::parse (rpc::makeProjectChangedNotification (dispatcher, "project.new", 42));
        INFO (n.dump());
        CHECK_FALSE (n.contains ("id"));
        CHECK (n["params"]["cause"] == "project.new");
        CHECK (n["params"]["version"] == 42);
        CHECK (n["params"]["project"] == dispatcher.dispatch ("project.get").value());
        // Matches the generated schema type.
        CHECK_NOTHROW (n["params"].get<vibe::schema::ProjectChangedParams>());
    }
}

TEST_CASE ("T-007 AC2 loopback address policy", "[rpc][security]")
{
    for (const auto* address : {"127.0.0.1", "127.1.2.3", "::1", "::ffff:127.0.0.1", "0:0:0:0:0:0:0:1"})
    {
        INFO (address);
        CHECK (rpc::isLoopbackAddress (address));
    }
    for (const auto* address : {"", "10.0.0.1", "192.168.1.5", "128.0.0.1", "1127.0.0.1", "127.0.0", "127.0.0.1.5",
                                "127.0.0.256", "::ffff:10.0.0.1", "::2", "fe80::1", "localhost", "127.0.0.1 "})
    {
        INFO (address);
        CHECK_FALSE (rpc::isLoopbackAddress (address));
    }
}

TEST_CASE ("T-007 AC2 origin policy", "[rpc][security]")
{
    CHECK (rpc::isAllowedOrigin (false, {})); // non-browser clients send no Origin

    for (const auto* origin : {"http://localhost", "http://localhost:5173", "http://127.0.0.1", "http://127.0.0.1:7653",
                               "http://[::1]:3000", "HTTP://LOCALHOST:5173", "ws://127.0.0.1:7653", "ws://localhost"})
    {
        INFO (origin);
        CHECK (rpc::isAllowedOrigin (true, origin));
    }
    for (const auto* origin : {"", "null", "file://", "http://evil.example", "http://localhost.evil.example",
                               "http://evil.example#localhost", "http://user@localhost", "http://localhost/path",
                               "http://localhost:abc", "ftp://localhost", "ws://evil.example", "http://127.0.0.2",
                               "http://.localhost", "http://a..localhost", "http://[::1", "http://evil_localhost"})
    {
        INFO (origin);
        CHECK_FALSE (rpc::isAllowedOrigin (true, origin));
    }
}

TEST_CASE ("T-012 origin policy is narrowed to the desktop WebView and loopback dev servers", "[rpc][security]")
{
    // The desktop app's WebView origins (JUCE WebBrowserComponent resource provider).
    for (const auto* origin : {"https://juce.backend", "juce://juce.backend", "HTTPS://JUCE.BACKEND"})
    {
        INFO (origin);
        CHECK (rpc::isAllowedOrigin (true, origin));
    }

    // No longer accepted: TLS localhost origins, *.localhost names, and anything that only resembles the
    // WebView origin.
    for (const auto* origin :
         {"https://localhost", "https://localhost:1", "https://127.0.0.1:5173", "wss://localhost",
          "wss://127.0.0.1:7653", "https://vibe.localhost", "http://ui.vibe.localhost:8080", "http://juce.backend",
          "https://juce.backend:443", "https://juce.backend/", "https://juce.backend.evil.example",
          "https://evil.juce.backend", "juce://evil.example", "juce://juce.backend:1", "juce://localhost"})
    {
        INFO (origin);
        CHECK_FALSE (rpc::isAllowedOrigin (true, origin));
    }
}

TEST_CASE ("T-007 AC2 Host header policy", "[rpc][security]")
{
    CHECK_FALSE (rpc::isAllowedHost (false, {})); // HTTP/1.1 requires Host

    for (const auto* host :
         {"127.0.0.1", "127.0.0.1:7653", "localhost", "localhost:5173", "LOCALHOST:1", "[::1]", "[::1]:7653"})
    {
        INFO (host);
        CHECK (rpc::isAllowedHost (true, host));
    }
    for (const auto* host :
         {"", "evil.example", "evil.example:7653", "localhost.evil.example", "vibe.localhost", "127.0.0.2",
          "127.0.0.1.evil.example", "127.0.0.1:", "127.0.0.1:abc", "127.0.0.1:123456", "[::1", "[::1]:", "[::1]x",
          "[::2]:7653", "localhost:80/path", "user@localhost", " localhost", "0.0.0.0", "::1"})
    {
        INFO (host);
        CHECK_FALSE (rpc::isAllowedHost (true, host));
    }
}
