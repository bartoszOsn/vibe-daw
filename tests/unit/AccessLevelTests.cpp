// T-024: engine-enforced access levels (full / read) in the dispatcher, the JSON-RPC layer and the
// connection policy. The end-to-end check over WebSocket is tests/rpc/test_permissions.py.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/rpc/ConnectionPolicy.h"
#include "vibe/rpc/JsonRpc.h"

#include <catch2/catch_test_macros.hpp>

#include <set>
#include <string>

using nlohmann::json;
using vibe::commands::AccessLevel;
using vibe::commands::CommandContext;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::CommandSpec;
using vibe::commands::ErrorCode;
using vibe::commands::ProjectRequirement;
namespace rpc = vibe::rpc;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object(),
           AccessLevel access = AccessLevel::full)
{
    const auto result = dispatcher.dispatch (method, params, access);
    INFO (std::string (method) << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

/** Clip ids of the project makeProject() builds. */
struct ProjectIds
{
    std::string midiClip;
    std::string audioClip;
    std::string device;          // T-041: the MIDI track's built-in synth
    std::string sampler;         // T-045: a second MIDI track's built-in Sampler
    std::string drumSynth;       // T-144: a third MIDI track's drum synth
    std::string instrumentTrack; // T-125
    std::string sampleFolder;    // T-148
    std::string sampleFile;      // T-149: an audio file in it
};

/** Waits until no sample folder is being scanned (T-148). */
void waitForSampleScan (CommandDispatcher& dispatcher)
{
    for (int i = 0; i < 500 && call (dispatcher, "samples.getFolders").at ("scanning") == true; ++i)
        vibe::test::pumpMessageLoop (10);
    REQUIRE (call (dispatcher, "samples.getFolders").at ("scanning") == false);
}

/** A project with a MIDI track, a clip and a note, and an audio track with a clip (T-023), so every query has
    something to report. */
ProjectIds makeProject (CommandDispatcher& dispatcher, const vibe::test::TestEngine& testEngine)
{
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", json{{"kind", "midi"}});
    vibe::test::pumpMessageLoop();
    const auto clip = call (dispatcher, "clip.createMidi",
                            json{{"trackId", track.at ("track").at ("id")}, {"start", 0}, {"length", 4}});
    vibe::test::pumpMessageLoop();
    call (dispatcher, "notes.add",
          json{{"clipId", clip.at ("clip").at ("id")},
               {"notes", json::array ({json{{"pitch", 60}, {"start", 0}, {"length", 1}, {"velocity", 100}}})}});
    vibe::test::pumpMessageLoop();

    const auto audioTrack = call (dispatcher, "track.create", json{{"kind", "audio"}});
    vibe::test::pumpMessageLoop();
    const auto wav = testEngine.tempDir().file ("access-sine.wav");
    REQUIRE (vibe::test::writeSineWav (wav));
    const auto audioClip = call (dispatcher, "clip.importAudio",
                                 json{{"trackId", audioTrack.at ("track").at ("id")},
                                      {"filePath", wav.getFullPathName().toStdString()},
                                      {"start", 0}});
    vibe::test::pumpMessageLoop();
    const auto device = call (dispatcher, "device.addInstrument", json{{"trackId", track.at ("track").at ("id")}});
    vibe::test::pumpMessageLoop();
    const auto samplerTrack = call (dispatcher, "track.create", json{{"kind", "midi"}});
    const auto sampler = call (dispatcher, "device.addInstrument",
                               json{{"trackId", samplerTrack.at ("track").at ("id")}, {"pluginId", "sampler"}});
    call (dispatcher, "sampler.addSound",
          json{{"deviceId", sampler.at ("device").at ("id")},
               {"sound", {{"filePath", wav.getFullPathName().toStdString()}}}}); // T-147: "s1"
    const auto drumTrack = call (dispatcher, "track.create", json{{"kind", "midi"}});
    const auto drumSynth = call (dispatcher, "device.addInstrument",
                                 json{{"trackId", drumTrack.at ("track").at ("id")}, {"pluginId", "drumSynth"}});
    vibe::test::pumpMessageLoop();
    const auto sampleFolder = testEngine.tempDir().path().getFullPathName().toStdString();
    call (dispatcher, "samples.addFolder", json{{"path", sampleFolder}});
    waitForSampleScan (dispatcher);
    return {clip.at ("clip").at ("id").get<std::string>(),
            audioClip.at ("clip").at ("id").get<std::string>(),
            device.at ("device").at ("id").get<std::string>(),
            sampler.at ("device").at ("id").get<std::string>(),
            drumSynth.at ("device").at ("id").get<std::string>(),
            track.at ("track").at ("id").get<std::string>(),
            sampleFolder,
            wav.getFullPathName().toStdString()};
}

/** Params that make each query succeed (queries must work on read connections). */
json queryParams (const std::string& method, const ProjectIds& ids)
{
    if (method == "notes.list")
        return json{{"clipId", ids.midiClip}};
    if (method == "clip.getPeaks")
        return json{{"clipId", ids.audioClip}, {"pointsPerBeat", 4}};
    if (method == "device.listParameters" || method == "device.listPresets" || method == "device.openEditor" ||
        method == "device.closeEditor" || method == "live.watch" || method == "live.unwatch" ||
        method == "live.getData") // T-127
        return json{{"deviceId", ids.device}};
    if (method == "device.getParameter")
        return json{{"deviceId", ids.device}, {"parameterId", "level"}};
    if (method == "track.noteOn" || method == "track.noteOff" || method == "track.playNote") // T-125
        return json{{"trackId", ids.instrumentTrack}, {"pitch", 60}};
    if (method == "sampler.getSounds")
        return json{{"deviceId", ids.sampler}};
    if (method == "sampler.getPeaks") // T-147
        return json{{"deviceId", ids.sampler}, {"soundId", "s1"}};
    if (method == "drumSynth.getWaveform") // T-144
        return json{{"deviceId", ids.drumSynth}, {"drum", "kick"}};
    if (method == "analysis.audition")
        return json{{"pluginId", "synth"}};
    if (method == "analysis.detectTempo") // T-133
        return json{{"clipId", ids.audioClip}};
    if (method == "samples.startPreview" || method == "samples.getPeaks" || method == "analysis.analyzeFile") // T-149
        return json{{"filePath", ids.sampleFile}};
    if (method == "samples.setPreviewVolume")
        return json{{"volumeDb", -6}};
    if (method == "automation.listTargets") // T-077
        return json{{"trackId", "master"}};
    if (method == "automation.get")
        return json{{"trackId", "master"}, {"target", "volume"}};
    if (method == "version.diff") // T-081: needs no saved version
        return json{{"from", "current"}, {"to", "current"}};
    if (method == "samples.listSubfolders") // T-148
        return json{{"path", ids.sampleFolder}};
    return json::object();
}
} // namespace

TEST_CASE ("T-024 ADR-021 mutates flags: only queries are mutates:false", "[commands][access][schema]")
{
    // ADR-021 rule: a command is mutating if it changes the project, writes a file at a caller-chosen path,
    // changes engine settings or devices, or controls transport or recording. Add new pure queries here.
    // Opening or closing a plugin editor window changes none of these (ADR-021, T-044); neither does writing a
    // spectrogram into the engine-owned temp folder (analysis.analyze, T-063); nor does auditioning a plugin in a
    // temporary edit (analysis.audition, T-065); nor does playing a live note (track.noteOn/noteOff/playNote, T-125);
    // nor does refreshing the in-memory sample index (samples.rescan, T-148);
    // nor does watching or measuring live data (live.watch/unwatch/getData, T-127).
    // One per line and sorted, so that parallel tasks do not conflict here.
    // clang-format off
    const std::set<std::string> queries{
        "analysis.analyze",
        "analysis.analyzeFile",
        "analysis.audition",
        "analysis.detectTempo",
        "analysis.masking",
        "app.getMcpInfo",
        "audio.getDevices",
        "automation.get",
        "automation.listTargets",
        "clip.getPeaks",
        "device.closeEditor",
        "device.getParameter",
        "device.listParameters",
        "device.listPresets",
        "device.openEditor",
        "drumSynth.getWaveform",
        "edit.getHistory",
        "live.getData",
        "live.unwatch",
        "live.watch",
        "midi.listInputs",
        "mixer.getMeters",
        "notes.list",
        "plugins.list",
        "project.get",
        "recovery.list",
        "sampler.getPeaks",
        "sampler.getSounds",
        "samples.getFolders",
        "samples.getPeaks",
        "samples.getPreview",
        "samples.listSubfolders",
        "samples.rescan",
        "samples.search",
        "samples.setPreviewVolume",
        "samples.startPreview",
        "samples.stopPreview",
        "settings.get",
        "track.list",
        "track.noteOff",
        "track.noteOn",
        "track.playNote",
        "transport.get",
        "version.diff",
        "version.list",
    };
    // clang-format on

    for (const auto& info : vibe::schema::commandRegistry)
    {
        const std::string name (info.name);
        INFO (name);
        CHECK (info.mutates == (queries.count (name) == 0));
    }
}

TEST_CASE ("T-024 AC1 read access: every mutates:true schema command returns permission_denied, project unchanged",
           "[commands][access]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto ids = makeProject (dispatcher, testEngine);
    const auto before = call (dispatcher, "project.get").dump();

    int refused = 0;
    for (const auto& info : vibe::schema::commandRegistry)
    {
        if (!info.mutates)
            continue;
        const std::string method (info.name);

        // Both empty params and params that would be valid for a full connection are refused.
        for (const auto& params : {json::object(), queryParams (method, ids)})
        {
            const auto result = dispatcher.dispatch (method, params, AccessLevel::read);
            INFO (method << " -> " << result.toJson().dump());
            REQUIRE_FALSE (result.ok());
            CHECK (result.error().code == ErrorCode::permissionDenied);
            CHECK (result.error().data.at ("method").get<std::string>() == method);
        }
        ++refused;
        vibe::test::pumpMessageLoop (5);
    }
    CHECK (refused > 0);
    CHECK (call (dispatcher, "project.get").dump() == before);
    CHECK (dispatcher.context().project()->undoManager().canUndo()); // full access history untouched
}

TEST_CASE ("T-024 AC1 read access: queries succeed", "[commands][access]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir; // outlives the project saved into it
    CommandDispatcher dispatcher (testEngine.engine());
    const auto ids = makeProject (dispatcher, testEngine);
    // T-079: version.list needs a saved project.
    call (dispatcher, "project.save", json{{"path", dir.file ("access.vibe").getFullPathName().toStdString()}});

    int queries = 0;
    for (const auto& info : vibe::schema::commandRegistry)
    {
        if (info.mutates)
            continue;
        const std::string method (info.name);
        if (method == "track.noteOn" || method == "track.playNote" || method == "live.getData" ||
            method == "samples.startPreview")
        {
            // T-125, T-127, T-149: allowed on read connections, but this engine has no audio device.
            const auto read = dispatcher.dispatch (method, queryParams (method, ids), AccessLevel::read);
            INFO (method << " -> " << read.toJson().dump());
            REQUIRE_FALSE (read.ok());
            CHECK (read.error().code == ErrorCode::notSupported);
            continue;
        }
        if (method == "device.openEditor" || method == "device.closeEditor")
        {
            // T-044: allowed on read connections, but a headless engine shows no windows.
            const auto read = dispatcher.dispatch (method, queryParams (method, ids), AccessLevel::read);
            INFO (method << " -> " << read.toJson().dump());
            REQUIRE_FALSE (read.ok());
            CHECK (read.error().code == ErrorCode::notSupported);
            continue;
        }
        const auto full = call (dispatcher, method, queryParams (method, ids));
        const auto read = call (dispatcher, method, queryParams (method, ids), AccessLevel::read);
        // positionSeconds may move with the real-time device; the second rescan may find the first one finished.
        if (method != "transport.get" && method != "samples.rescan")
            CHECK (read == full);
        if (method == "samples.rescan")
            waitForSampleScan (dispatcher); // the later queries report `scanning`
        ++queries;
    }
    CHECK (queries >= 4);
}

TEST_CASE ("T-024 read access applies to custom commands by their mutates flag", "[commands][access]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    int mutatingCalls = 0;
    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.mutate", false, ProjectRequirement::none, true},
                                               [&] (CommandContext&, const json&)
                                               {
                                                   ++mutatingCalls;
                                                   return json::object();
                                               }));
    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.query", false, ProjectRequirement::none, false},
                                               [] (CommandContext&, const json&) { return json{{"ok", true}}; }));

    const auto refused = dispatcher.dispatch ("test.mutate", nullptr, AccessLevel::read);
    REQUIRE_FALSE (refused.ok());
    CHECK (refused.error().code == ErrorCode::permissionDenied);
    CHECK (mutatingCalls == 0);

    CHECK (dispatcher.dispatch ("test.query", nullptr, AccessLevel::read).ok());

    // An unknown command stays unknown_command on a read connection.
    const auto unknown = dispatcher.dispatch ("no.suchCommand", nullptr, AccessLevel::read);
    REQUIRE_FALSE (unknown.ok());
    CHECK (unknown.error().code == ErrorCode::unknownCommand);
}

TEST_CASE ("T-024 AC3 default access is full", "[commands][access]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    REQUIRE (dispatcher.dispatch ("project.new").ok());
    CHECK (dispatcher.dispatch ("track.create", json{{"kind", "audio"}}).ok());
    vibe::test::pumpMessageLoop();
    CHECK (rpc::accessLevelFromRequestUri ("/") == AccessLevel::full);
    CHECK (rpc::accessLevelFromRequestUri ("") == AccessLevel::full);
}

TEST_CASE ("T-024 permission_denied over JSON-RPC is -32012 with data.method", "[rpc][access]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    REQUIRE (dispatcher.dispatch ("project.new").ok());
    const auto before = dispatcher.dispatch ("project.get").value().dump();

    const auto request =
        json{{"jsonrpc", "2.0"}, {"id", 3}, {"method", "track.create"}, {"params", {{"kind", "midi"}}}}.dump();
    const auto outcome = rpc::handleJsonRpcMessage (request, dispatcher, AccessLevel::read);
    REQUIRE (outcome.response.has_value());
    CHECK_FALSE (outcome.projectChanged);

    const auto response = json::parse (*outcome.response);
    INFO (response.dump());
    CHECK (response.at ("id") == 3);
    CHECK (response.at ("error").at ("code") == rpc::errorCodes::permissionDenied);
    CHECK (rpc::errorCodes::permissionDenied == -32012);
    CHECK (response.at ("error").at ("data").at ("code").get<std::string>() == "permission_denied");
    CHECK (response.at ("error").at ("data").at ("method").get<std::string>() == "track.create");

    // A JSON-RPC notification (no id) is refused silently.
    const auto notification =
        json{{"jsonrpc", "2.0"}, {"method", "track.create"}, {"params", {{"kind", "midi"}}}}.dump();
    const auto silent = rpc::handleJsonRpcMessage (notification, dispatcher, AccessLevel::read);
    CHECK_FALSE (silent.response.has_value());
    CHECK_FALSE (silent.projectChanged);

    CHECK (dispatcher.dispatch ("project.get").value().dump() == before);
    CHECK (vibe::commands::toString (ErrorCode::permissionDenied) == "permission_denied");
}

TEST_CASE ("T-024 access level from the WebSocket request URI", "[rpc][access][security]")
{
    using rpc::accessLevelFromRequestUri;

    CHECK (accessLevelFromRequestUri ("/") == AccessLevel::full);
    CHECK (accessLevelFromRequestUri ("/?") == AccessLevel::full);
    CHECK (accessLevelFromRequestUri ("/?access=full") == AccessLevel::full);
    CHECK (accessLevelFromRequestUri ("/?access=read") == AccessLevel::read);
    CHECK (accessLevelFromRequestUri ("?access=read") == AccessLevel::read);
    CHECK (accessLevelFromRequestUri ("/rpc?access=read") == AccessLevel::read);
    CHECK (accessLevelFromRequestUri ("/?access=read&") == AccessLevel::read);
    CHECK (accessLevelFromRequestUri ("/?&access=read") == AccessLevel::read);
    CHECK (accessLevelFromRequestUri ("/?access=read#frag") == AccessLevel::read);

    // Never silently upgraded to full: anything unexpected is refused.
    for (const auto* uri :
         {"/?access=READ", "/?access=Read", "/?access=", "/?access", "/?access=readonly", "/?access=read&access=read",
          "/?access=read&access=full", "/?access=full&access=read", "/?acess=read", "/?Access=read", "/?access%3Dread",
          "/?mode=read", "/?access=%72ead", "/?access=read&x=1", "/?access= read"})
    {
        INFO (uri);
        CHECK_FALSE (accessLevelFromRequestUri (uri).has_value());
    }
}
