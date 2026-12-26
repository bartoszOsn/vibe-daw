#include "vibe/schema/Commands.h"
#include "vibe/schema/Samples.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>
#include <tuple>
#include <type_traits>

using nlohmann::json;
namespace schema = vibe::schema;

namespace
{
template <typename T>
T roundTrip (const T& value)
{
    const json j = value;
    // Through text as well, as the RPC layer will do.
    return json::parse (j.dump()).get<T>();
}

template <typename T>
void checkRoundTrip (const char* command, const char* part)
{
    INFO (command << " " << part);
    const auto full = schema::samples::full<T>();
    const auto minimal = schema::samples::minimal<T>();
    CHECK (roundTrip (full) == full);
    CHECK (roundTrip (minimal) == minimal);
    CHECK (json (roundTrip (full)) == json (full));
}

template <typename... Commands>
void checkAllCommands (std::tuple<Commands...>*)
{
    (checkRoundTrip<typename Commands::Params> (Commands::name.data(), "params"), ...);
    (checkRoundTrip<typename Commands::Result> (Commands::name.data(), "result"), ...);
}

template <typename T>
std::string parseError (const json& j)
{
    try
    {
        (void)j.get<T>();
    }
    catch (const schema::SchemaError& e)
    {
        return e.what();
    }
    return "<no error>";
}
} // namespace

TEST_CASE ("T-004 AC3 every generated params and result type round-trips through JSON", "[schema]")
{
    checkAllCommands (static_cast<schema::commands::All*> (nullptr));
}

TEST_CASE ("T-004 AC3 project.new params round-trip with and without optional fields", "[schema]")
{
    schema::ProjectNewParams params;
    CHECK (json (params) == json::object());
    CHECK (roundTrip (params) == params);

    params.tempoBpm = 133.5;
    params.timeSignature = schema::TimeSignature{7, 8};
    const json j = params;
    CHECK (j == json::parse (R"({"tempoBpm":133.5,"timeSignature":{"numerator":7,"denominator":8}})"));
    CHECK (roundTrip (params) == params);
}

TEST_CASE ("T-004 AC3 project.get result with nested objects, arrays and enums round-trips", "[schema]")
{
    schema::ProjectGetResult project;
    project.tempoBpm = 120.0;
    project.timeSignature = {4, 4};
    project.loop = {true, 8.0, 4.0};
    const schema::Clip clip{
        "c1", "t1", schema::ClipKind::midi, "Beat", 4.0, 2.5, 3, "00ff", "#3FA9F5", true, {}, {}, {}, {}, {}, {},
        {},   {}};
    const schema::Clip take{
        "c2",
        "t2",
        schema::ClipKind::audio,
        "Take",
        0.0,
        2.0,
        {},
        {},
        "#FF0000",
        false,
        "audio/ab.wav",
        -6.0,
        1.0,
        0.5,
        0.25,
        schema::ClipLoop{0.0, 1.5, 0.25},
        schema::ClipWarp{97.5, schema::ClipWarpState::failed, "disk full"},
        schema::ClipPitch{-3,
                          12.5,
                          schema::ClipWarpState::ready,
                          {}}}; // T-022: gain, fades, offset; T-119: loop; T-132: warp; T-133: pitch
    const schema::Device synth{"d1", schema::DeviceKind::builtin, "synth", "Synth", true, std::nullopt, true,
                               "t2"};          // T-040: bypassed; T-136: sidechain
    const schema::Send send{"t3", -6.5, true}; // T-048
    const schema::AutomationSummary automation{"volume", false, 2, "0123456789abcdef"}; // T-077
    const schema::Layer layer{"l1",   "Kick",      schema::LayerKind::output, 1, "l0", {synth}, -3.0, 0.5, true, false,
                              {send}, {automation}}; // T-138
    project.tracks = {{"t1",
                       "Drums",
                       schema::TrackKind::midi,
                       {},
                       {clip},
                       {synth},
                       std::vector<schema::Layer>{layer}, // T-138
                       -6.5,
                       0.25,
                       true,
                       false,
                       {},
                       schema::TrackMonitor::auto_,
                       false,
                       {send},
                       {automation},
                       "#3FA9F5"}, // T-124 color
                      {"t2",
                       "Vocals",
                       schema::TrackKind::audio,
                       "g1", // T-122 parentId
                       {take},
                       {},
                       {},
                       -100.0,
                       -1.0,
                       false,
                       true, // T-047 mixer
                       schema::TrackInput{std::vector<std::string>{"In 1", "In 2"}, {}, true},
                       schema::TrackMonitor::in,
                       true,
                       {},
                       {},
                       {}},
                      // T-071: input, monitor, armed
                      {"t3",
                       "Reverb",
                       schema::TrackKind::return_,
                       {},
                       {},
                       {},
                       {},
                       0.0,
                       0.0,
                       false,
                       false,
                       {},
                       schema::TrackMonitor::auto_,
                       false,
                       {},
                       {},
                       {}}};                              // T-048
    project.master = {"master", {synth}, -3.5, -0.5, {}}; // T-049
    project.dirty = true;                                 // T-034

    const json j = project;
    CHECK (j == json::parse (R"({"tempoBpm":120.0,"timeSignature":{"numerator":4,"denominator":4},
        "loop":{"enabled":true,"start":8.0,"length":4.0},"tracks":[{"id":"t1","name":"Drums","kind":"midi","clips":[{"id":"c1","trackId":"t1","kind":"midi",
        "name":"Beat","start":4.0,"length":2.5,"noteCount":3,"notesHash":"00ff","color":"#3FA9F5","muted":true}],
        "devices":[{"id":"d1","kind":"builtin","pluginId":"synth","name":"Synth","bypassed":true,"supportsSidechain":true,"sidechainSourceTrackId":"t2"}],
        "layers":[{"id":"l1","name":"Kick","kind":"output","outputIndex":1,"outputOf":"l0","devices":[{"id":"d1","kind":"builtin","pluginId":"synth","name":"Synth","bypassed":true,"supportsSidechain":true,"sidechainSourceTrackId":"t2"}],
        "volumeDb":-3.0,"pan":0.5,"muted":true,"soloed":false,"sends":[{"returnTrackId":"t3","levelDb":-6.5,"preFader":true}],
        "automation":[{"target":"volume","enabled":false,"pointCount":2,"pointsHash":"0123456789abcdef"}]}],"volumeDb":-6.5,"pan":0.25,"muted":true,"soloed":false,"monitor":"auto","armed":false,
        "sends":[{"returnTrackId":"t3","levelDb":-6.5,"preFader":true}],
        "automation":[{"target":"volume","enabled":false,"pointCount":2,"pointsHash":"0123456789abcdef"}],"color":"#3FA9F5"},
        {"id":"t2","name":"Vocals","kind":"audio","parentId":"g1","clips":[{"id":"c2","trackId":"t2","kind":"audio","name":"Take",
        "start":0.0,"length":2.0,"color":"#FF0000","muted":false,"audioFile":"audio/ab.wav","gainDb":-6.0,"fadeIn":1.0,
        "fadeOut":0.5,"offset":0.25,"loop":{"start":0.0,"length":1.5,"offset":0.25},"warp":{"sourceBpm":97.5,"state":"failed","error":"disk full"},"pitch":{"semitones":-3,"cents":12.5,"state":"ready"}}],"devices":[],"volumeDb":-100.0,"pan":-1.0,"muted":false,"soloed":true,
        "input":{"audioChannels":["In 1","In 2"],"available":true},"monitor":"in","armed":true,"sends":[],"automation":[]},
        {"id":"t3","name":"Reverb","kind":"return","clips":[],"devices":[],"volumeDb":0.0,"pan":0.0,"muted":false,
        "soloed":false,"monitor":"auto","armed":false,"sends":[],"automation":[]}],
        "master":{"id":"master","devices":[{"id":"d1","kind":"builtin","pluginId":"synth","name":"Synth","bypassed":true,"supportsSidechain":true,"sidechainSourceTrackId":"t2"}],
        "volumeDb":-3.5,"pan":-0.5,"automation":[]},"dirty":true})"));
    CHECK (roundTrip (project) == project);

    schema::ProjectNewResult result{project};
    CHECK (roundTrip (result) == result);
}

TEST_CASE ("T-004 AC3 edit.undo and edit.redo round-trip", "[schema]")
{
    CHECK (json (schema::EditUndoParams{}) == json::object());
    const schema::EditUndoResult undone{true, "Create track"};
    CHECK (roundTrip (undone) == undone);
    const schema::EditRedoResult nothing{false, std::nullopt};
    CHECK (json (nothing) == json::parse (R"({"applied":false})"));
    CHECK (roundTrip (nothing) == nothing);
}

TEST_CASE ("T-004 parsing rejects JSON that does not match the schema", "[schema]")
{
    using Catch::Matchers::ContainsSubstring;
    using schema::Project;
    using schema::ProjectNewParams;

    CHECK_THAT (parseError<ProjectNewParams> (json::array()), ContainsSubstring ("expected an object"));
    CHECK_THAT (parseError<ProjectNewParams> (json::parse (R"({"tempo":120})")),
                ContainsSubstring ("unknown property 'tempo'"));
    CHECK_THAT (parseError<ProjectNewParams> (json::parse (R"({"tempoBpm":"fast"})")),
                ContainsSubstring ("ProjectNewParams.tempoBpm: expected a number"));
    CHECK_THAT (parseError<ProjectNewParams> (json::parse (R"({"tempoBpm":5})")), ContainsSubstring ("must be >= 20"));
    CHECK_THAT (parseError<ProjectNewParams> (json::parse (R"({"timeSignature":{"numerator":4}})")),
                ContainsSubstring ("ProjectNewParams.timeSignature: missing required property 'denominator'"));
    CHECK_THAT (parseError<ProjectNewParams> (json::parse (R"({"timeSignature":{"numerator":4.5,"denominator":4}})")),
                ContainsSubstring ("expected an integer"));
    CHECK_THAT (parseError<Project> (json::parse (R"({"tempoBpm":120,"timeSignature":{"numerator":4,"denominator":4},
        "loop":{"enabled":false,"start":0,"length":16},"tracks":[{"id":"a","name":"A","kind":"video","clips":[],"devices":[]}]})")),
                ContainsSubstring ("Project.tracks[0].kind: unknown value 'video'"));
}

TEST_CASE ("T-004 optional properties sent as null are treated as absent", "[schema]")
{
    const auto params = json::parse (R"({"tempoBpm":null,"timeSignature":null})").get<schema::ProjectNewParams>();
    CHECK_FALSE (params.tempoBpm.has_value());
    CHECK_FALSE (params.timeSignature.has_value());
    CHECK (json::parse (R"({"applied":false,"description":null})").get<schema::EditUndoResult>() ==
           schema::EditUndoResult{false, std::nullopt});

    // A required property may not be null.
    CHECK_THAT (parseError<schema::TimeSignature> (json::parse (R"({"numerator":null,"denominator":4})")),
                Catch::Matchers::ContainsSubstring ("TimeSignature.numerator: expected an integer"));
}

TEST_CASE ("T-004 integer properties accept integral floats and reject fractional ones", "[schema]")
{
    using Catch::Matchers::ContainsSubstring;
    const auto ts = json::parse (R"({"numerator":4.0,"denominator":8.0})").get<schema::TimeSignature>();
    CHECK (ts == schema::TimeSignature{4, 8});
    CHECK_THAT (parseError<schema::TimeSignature> (json::parse (R"({"numerator":4.5,"denominator":4})")),
                ContainsSubstring ("TimeSignature.numerator: expected an integer"));
    CHECK_THAT (parseError<schema::TimeSignature> (json::parse (R"({"numerator":1e300,"denominator":4})")),
                ContainsSubstring ("integer out of range"));
    // Range checks still apply to the converted value.
    CHECK_THAT (parseError<schema::TimeSignature> (json::parse (R"({"numerator":0.0,"denominator":4})")),
                ContainsSubstring ("must be >= 1"));
}

TEST_CASE ("T-004 command registry exposes name, undoable and mcp flags", "[schema]")
{
    for (const auto& info : schema::commandRegistry)
        CHECK (schema::findCommand (info.name) == &info);

    REQUIRE (schema::commandRegistry.size() == std::tuple_size_v<schema::commands::All>);
    for (std::size_t i = 1; i < schema::commandRegistry.size(); ++i)
        CHECK (schema::commandRegistry[i - 1].name < schema::commandRegistry[i].name);

    const auto* get = schema::findCommand ("project.get");
    REQUIRE (get != nullptr);
    CHECK (get->name == "project.get");
    CHECK_FALSE (get->undoable);
    CHECK (get->mcp);
    CHECK (schema::findCommand ("edit.undo") != nullptr);
    CHECK (schema::findCommand ("no.such") == nullptr);

    STATIC_REQUIRE (schema::commands::ProjectGet::name == "project.get");
    STATIC_REQUIRE (std::is_same_v<schema::commands::ProjectGet::Result, schema::Project>);
    STATIC_REQUIRE (std::is_same_v<schema::commands::ProjectNew::Params, schema::ProjectNewParams>);
}
