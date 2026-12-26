#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;

namespace
{
std::string describe (const CommandResult& result)
{
    return result.toJson().dump();
}

/** Dispatches and requires success; returns the result value. */
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " -> " << describe (result));
    REQUIRE (result.ok());
    return result.value();
}

/** project.get output as the exact string a client would receive (nlohmann sorts object keys), followed by the
    device.listParameters output of every device (T-041: parameter values are not part of project.get) and the
    sampler.getSounds output of every sampler (T-045). Without the state of stretched audio (T-132), which changes on
    its own. */
std::string projectJson (CommandDispatcher& dispatcher)
{
    auto project = call (dispatcher, "project.get");
    if (project.contains ("tracks"))
        for (auto& track : project.at ("tracks"))
            for (auto& clip : track.at ("clips"))
                for (const auto* stretched : {"warp", "pitch"})
                    if (clip.contains (stretched))
                        clip.at (stretched).erase ("state");
    auto text = project.dump();
    if (project.contains ("tracks"))
        for (const auto& track : project.at ("tracks"))
            for (const auto& device : track.at ("devices"))
            {
                text += "\n" + call (dispatcher, "device.listParameters", {{"deviceId", device.at ("id")}}).dump();
                // T-045: a sampler's sounds are not part of project.get either.
                if (device.at ("pluginId") == "sampler")
                    text += "\n" + call (dispatcher, "sampler.getSounds", {{"deviceId", device.at ("id")}}).dump();
            }
    return text;
}

/** Test-only undoable commands. They mutate the Edit like real handlers would (through its
    UndoManager), so AC3 is proven before the first undoable schema command (T-009/T-015/T-016) exists. */
void registerTestCommands (CommandDispatcher& dispatcher)
{
    using vibe::commands::CommandContext;
    using vibe::commands::CommandSpec;

    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.setTempo", true},
                                               [] (CommandContext& context, const json& params)
                                               {
                                                   auto& edit = context.requireProject().edit();
                                                   edit.tempoSequence.getTempo (0)->setBpm (
                                                       params.at ("bpm").get<double>());
                                                   return json::object();
                                               }));

    REQUIRE (dispatcher.registerCustomCommand (
        CommandSpec{"test.addAudioTrack", true},
        [] (CommandContext& context, const json& params)
        {
            auto& edit = context.requireProject().edit();
            auto existing = tracktion::getAudioTracks (edit);
            auto track = edit.insertNewAudioTrack (
                tracktion::TrackInsertPoint (nullptr, existing.isEmpty() ? nullptr : existing.getLast()), nullptr,
                false);
            track->setName (juce::String (params.at ("name").get<std::string>()));
            return json::object();
        }));

    // Two mutations in one command: must still be a single undo step.
    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.tempoAndTrack", true},
                                               [] (CommandContext& context, const json&)
                                               {
                                                   auto& edit = context.requireProject().edit();
                                                   edit.tempoSequence.getTempo (0)->setBpm (90.0);
                                                   edit.insertNewAudioTrack (
                                                       tracktion::TrackInsertPoint (nullptr, nullptr), nullptr, false);
                                                   return json::object();
                                               }));

    // Mutates, then fails: the partial change must be rolled back.
    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.failAfterChange", true},
                                               [] (CommandContext& context, const json&) -> json
                                               {
                                                   auto& edit = context.requireProject().edit();
                                                   edit.tempoSequence.getTempo (0)->setBpm (60.0);
                                                   throw std::runtime_error ("boom");
                                               }));
}

struct UndoCase
{
    std::string method;
    /** String values "$track<N>" are replaced by the id of the N-th track, "$clip<N>" by the id of the N-th clip
        (all tracks top to bottom, each track's clips in order), "$layer<N>" likewise (T-138) and "$note<N>" by the id
       of the N-th note of the first clip (notes.list order), resolved when the command runs (setup commands too). */
    json params;
    /** Commands run before the snapshot (not undone), e.g. to create a track a command edits. */
    std::vector<std::pair<std::string, json>> setup;
    /** T-040: scan the test VST3 plugins before project.new (prepareTestPlugins()); "$plugin:<name>" is then
        replaced by the catalogue id of the plugin with that name and "$device<N>" by the id of the N-th device
        (all tracks top to bottom, each track's chain in order). */
    bool testPlugins = false;
};

/** T-040: puts the test VST3 plugins into the catalogue (vibe-engine is the scanner child). */
void prepareTestPlugins (CommandDispatcher& dispatcher)
{
    dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
    const auto result = dispatcher.dispatch (
        "plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
    INFO (result.toJson().dump());
    REQUIRE (result.ok());
    REQUIRE (result.value().at ("plugins").size() == 2);
}

/**
    AC3 cases. Every undoable schema command must be listed here (checked below), so tasks adding
    undoable commands (track.create, clip.*, transport.setTempo, ...) extend this table.
*/
/** Two MIDI tracks; the first has one clip (0..4 beats) with two notes. */
std::vector<std::pair<std::string, json>> clipWithNotesSetup()
{
    return {{"track.create", {{"kind", "midi"}}},
            {"track.create", {{"kind", "midi"}}},
            {"clip.createMidi", {{"trackId", "$track0"}, {"start", 0}, {"length", 4}}},
            {"notes.add",
             {{"clipId", "$clip0"},
              {"notes",
               {{{"pitch", 60}, {"start", 0}, {"length", 1}, {"velocity", 100}},
                {{"pitch", 64}, {"start", 2}, {"length", 1}}}}}}};
}

/** T-021: a 1 s 440 Hz WAV in this test process's temp root, written on first use. */
std::string importFixturePath()
{
    static const auto file = []
    {
        const auto wav = vibe::test::processTempRoot().getChildFile ("undo-case-sine.wav");
        if (!vibe::test::writeSineWav (wav))
            throw std::runtime_error ("cannot write the WAV fixture");
        return wav;
    }();
    return file.getFullPathName().toStdString();
}

/** T-022: two audio tracks; the first has the 1 s WAV fixture imported at beat 0 (2 beats at 120 BPM). */
std::vector<std::pair<std::string, json>> audioClipSetup()
{
    return {{"track.create", {{"kind", "audio"}}},
            {"track.create", {{"kind", "audio"}}},
            {"clip.importAudio", {{"trackId", "$track0"}, {"filePath", importFixturePath()}, {"start", 0}}}};
}

/** T-138: a MIDI track with a rack of two layers. */
std::vector<std::pair<std::string, json>> rackSetup()
{
    return {{"track.create", {{"kind", "midi"}}},
            {"rack.create", {{"trackId", "$track0"}}},
            {"layer.add", {{"trackId", "$track0"}, {"name", "First"}}},
            {"layer.add", {{"trackId", "$track0"}, {"name", "Second"}}}};
}

std::vector<UndoCase> undoCases()
{
    return {
        {"test.setTempo", {{"bpm", 133.5}}, {}},
        {"test.addAudioTrack", {{"name", "Bass"}}, {}},
        {"test.addAudioTrack", {{"name", "Keys"}}, {{"test.addAudioTrack", {{"name", "Drums"}}}}},
        {"test.tempoAndTrack", json::object(), {}},
        {"track.create", {{"kind", "midi"}}, {}},
        {"track.create", {{"kind", "audio"}, {"name", "Gtr"}, {"index", 0}}, {{"track.create", {{"kind", "midi"}}}}},
        {"track.delete",
         {{"trackId", "$track1"}},
         {{"track.create", {{"kind", "midi"}}}, {"track.create", {{"kind", "audio"}}}}},
        {"track.rename", {{"trackId", "$track0"}, {"name", "Lead"}}, {{"track.create", {{"kind", "midi"}}}}},
        {"track.move",
         {{"trackId", "$track0"}, {"index", 1}},
         {{"track.create", {{"kind", "midi"}}}, {"track.create", {{"kind", "audio"}}}}},
        // T-122: groups ($track0 is the group after track.group).
        {"track.group",
         {{"trackIds", {"$track0", "$track2"}}},
         {{"track.create", {{"kind", "midi"}}},
          {"track.create", {{"kind", "audio"}}},
          {"track.create", {{"kind", "audio"}}}}},
        {"track.ungroup",
         {{"trackId", "$track0"}},
         {{"track.create", {{"kind", "midi"}}},
          {"track.create", {{"kind", "audio"}}},
          {"track.group", {{"trackIds", {"$track0", "$track1"}}}}}},
        // T-124.
        {"track.duplicate", {{"trackIds", {"$track0"}}}, clipWithNotesSetup()},
        {"track.setColor", {{"trackId", "$track0"}, {"color", "#3FA9F5"}}, clipWithNotesSetup()},
        {"mixer.adjust",
         {{"trackIds", {"$track0", "$track1", "master"}}, {"volumeDeltaDb", -3}, {"panDelta", 0.25}},
         clipWithNotesSetup()},
        // T-123: into a group, and deleting a group with its tracks.
        {"track.move",
         {{"trackId", "$track0"}, {"index", 1}, {"parentId", "$track1"}},
         {{"track.create", {{"kind", "midi"}}},
          {"track.create", {{"kind", "audio"}}},
          {"track.group", {{"trackIds", {"$track1"}}}}}},
        {"track.delete",
         {{"trackId", "$track0"}},
         {{"track.create", {{"kind", "midi"}}},
          {"track.create", {{"kind", "audio"}}},
          {"track.group", {{"trackIds", {"$track0", "$track1"}}}}}},
        // T-015: clips and notes.
        {"clip.createMidi",
         {{"trackId", "$track0"}, {"start", 4}, {"length", 4}},
         {{"track.create", {{"kind", "midi"}}}}},
        {"clip.createMidi",
         {{"trackId", "$track0"}, {"start", 0.5}, {"length", 1.25}, {"name", "Hook"}},
         {{"track.create", {{"kind", "midi"}}},
          {"clip.createMidi", {{"trackId", "$track0"}, {"start", 2}, {"length", 2}}}}},
        {"clip.delete", {{"clipId", "$clip0"}}, clipWithNotesSetup()},
        {"clip.move", {{"clipId", "$clip0"}, {"start", 8}}, clipWithNotesSetup()},
        {"clip.move", {{"clipId", "$clip0"}, {"trackId", "$track1"}, {"start", 1}}, clipWithNotesSetup()},
        {"clip.resize", {{"clipId", "$clip0"}, {"length", 16}}, clipWithNotesSetup()},
        {"notes.add",
         {{"clipId", "$clip0"}, {"notes", {{{"pitch", 72}, {"start", 1.5}, {"length", 0.5}, {"velocity", 30}}}}},
         clipWithNotesSetup()},
        {"notes.remove", {{"clipId", "$clip0"}, {"noteIds", {"$note1", "$note0"}}}, clipWithNotesSetup()},
        // T-019: note editing.
        {"notes.update",
         {{"clipId", "$clip0"},
          {"notes",
           {{{"id", "$note0"}, {"pitch", 61}, {"start", 0.5}, {"muted", true}}, {{"id", "$note1"}, {"velocity", 7}}}}},
         clipWithNotesSetup()},
        {"notes.quantize",
         {{"clipId", "$clip0"}, {"grid", 1.5}, {"strength", 0.5}, {"quantizeEnds", true}},
         clipWithNotesSetup()},
        {"notes.transpose", {{"clipId", "$clip0"}, {"semitones", 5}}, clipWithNotesSetup()},
        // T-156
        {"notes.split", {{"clipId", "$clip0"}, {"noteIds", {"$note1"}}, {"at", 2.25}}, clipWithNotesSetup()},
        {"notes.humanize", {{"clipId", "$clip0"}, {"amount", 1}, {"seed", 7}}, clipWithNotesSetup()},
        // T-020: clip editing.
        {"clip.duplicate", {{"clipId", "$clip0"}}, clipWithNotesSetup()},
        {"clip.duplicate", {{"clipId", "$clip0"}, {"trackId", "$track1"}, {"start", 2}}, clipWithNotesSetup()},
        {"clip.split", {{"clipId", "$clip0"}, {"beat", 2.5}}, clipWithNotesSetup()},
        {"clip.update",
         {{"clipId", "$clip0"}, {"name", "Hook"}, {"color", "#FF0000"}, {"muted", true}},
         clipWithNotesSetup()},
        // T-021: audio import.
        {"clip.importAudio",
         {{"trackId", "$track0"}, {"filePath", importFixturePath()}, {"start", 4}},
         {{"track.create", {{"kind", "audio"}}}}},
        {"clip.delete",
         {{"clipId", "$clip0"}},
         {{"track.create", {{"kind", "audio"}}},
          {"clip.importAudio", {{"trackId", "$track0"}, {"filePath", importFixturePath()}, {"start", 0}}}}},
        // T-022: audio clip edits and properties (AC4).
        {"clip.move", {{"clipId", "$clip0"}, {"start", 6}}, audioClipSetup()},
        {"clip.move", {{"clipId", "$clip0"}, {"trackId", "$track1"}}, audioClipSetup()},
        {"clip.resize", {{"clipId", "$clip0"}, {"length", 1.25}}, audioClipSetup()},
        {"clip.split", {{"clipId", "$clip0"}, {"beat", 1}}, audioClipSetup()},
        {"clip.duplicate", {{"clipId", "$clip0"}}, audioClipSetup()},
        {"clip.update", {{"clipId", "$clip0"}, {"name", "Take 2"}, {"muted", true}}, audioClipSetup()},
        {"clip.setGain", {{"clipId", "$clip0"}, {"gainDb", -6}}, audioClipSetup()},
        {"clip.setFades", {{"clipId", "$clip0"}, {"fadeIn", 0.5}, {"fadeOut", 0.25}}, audioClipSetup()},
        {"clip.setFades",
         {{"clipId", "$clip0"}, {"fadeOut", 0}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"clip.setFades", {{"clipId", "$clip0"}, {"fadeIn", 1}, {"fadeOut", 1}}});
             return setup;
         }()},
        {"clip.setOffset", {{"clipId", "$clip0"}, {"offset", 0.5}}, audioClipSetup()},
        // T-028: left-edge trim/extend (notes rebased, a note before the new start removed; audio offset).
        {"clip.setStart", {{"clipId", "$clip0"}, {"start", 1}}, clipWithNotesSetup()},
        {"clip.setStart",
         {{"clipId", "$clip0"}, {"start", 1.5}},
         []
         {
             auto setup = clipWithNotesSetup();
             setup.push_back ({"clip.move", {{"clipId", "$clip0"}, {"start", 4}}});
             setup.push_back ({"clip.resize", {{"clipId", "$clip0"}, {"length", 2}}}); // hides the note at 2
             return setup;
         }()},
        {"clip.setStart", {{"clipId", "$clip0"}, {"start", 0.5}}, audioClipSetup()},
        {"clip.setStart",
         {{"clipId", "$clip0"}, {"start", 0.25}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"clip.setStart", {{"clipId", "$clip0"}, {"start", 1}}});
             setup.push_back ({"clip.setFades", {{"clipId", "$clip0"}, {"fadeIn", 0.5}, {"fadeOut", 0.5}}});
             return setup;
         }()},
        // T-119: clip loops, switched on and off (switching off trims the clip and removes a note).
        {"clip.setLoop", {{"clipId", "$clip0"}, {"enabled", true}, {"loopLength", 1}}, clipWithNotesSetup()},
        {"clip.setLoop",
         {{"clipId", "$clip0"}, {"enabled", false}},
         []
         {
             auto setup = clipWithNotesSetup();
             setup.push_back ({"clip.setLoop", {{"clipId", "$clip0"}, {"enabled", true}, {"loopLength", 2}}});
             setup.push_back ({"clip.setStart", {{"clipId", "$clip0"}, {"start", 1}}});
             return setup;
         }()},
        {"clip.setLoop", {{"clipId", "$clip0"}, {"enabled", true}, {"loopStart", 0.5}}, audioClipSetup()},
        // T-132: warp, switched on (the clip gets longer) and off.
        {"clip.setWarp", {{"clipId", "$clip0"}, {"enabled", true}, {"sourceBpm", 150}}, audioClipSetup()},
        {"clip.setWarp",
         {{"clipId", "$clip0"}, {"enabled", false}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"clip.setWarp", {{"clipId", "$clip0"}, {"enabled", true}, {"sourceBpm", 90}}});
             return setup;
         }()},
        // T-133: pitch, changed and back to the file's own.
        {"clip.setPitch", {{"clipId", "$clip0"}, {"semitones", 7}, {"cents", -20}}, audioClipSetup()},
        {"clip.setPitch",
         {{"clipId", "$clip0"}, {"semitones", 0}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"clip.setPitch", {{"clipId", "$clip0"}, {"semitones", -12}}});
             return setup;
         }()},
        // T-017: devices.
        {"device.addInstrument", {{"trackId", "$track0"}}, {{"track.create", {{"kind", "midi"}}}}},
        {"device.addInstrument",
         {{"trackId", "$track0"}, {"kind", "builtin"}, {"pluginId", "synth"}},
         {{"track.create", {{"kind", "midi"}}}, {"device.addInstrument", {{"trackId", "$track0"}}}}},
        // T-040: device chain with the test VST3 plugins.
        {"device.addInstrument",
         {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestSynth"}},
         {{"track.create", {{"kind", "midi"}}}, {"device.addInstrument", {{"trackId", "$track0"}}}},
         true},
        {"device.addEffect",
         {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}},
         {{"track.create", {{"kind", "midi"}}}, {"device.addInstrument", {{"trackId", "$track0"}}}},
         true},
        {"device.addEffect",
         {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}, {"index", 0}},
         audioClipSetup(),
         true},
        {"device.remove",
         {{"deviceId", "$device0"}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}}}},
         true},
        {"device.remove",
         {{"deviceId", "$device1"}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestSynth"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}}}},
         true},
        {"device.move",
         {{"deviceId", "$device2"}, {"index", 0}},
         {{"track.create", {{"kind", "audio"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}}}},
         true},
        {"device.setBypass",
         {{"deviceId", "$device1"}, {"bypassed", true}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}}}},
         true},
        {"device.setBypass",
         {{"deviceId", "$device0"}, {"bypassed", false}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}}},
          {"device.setBypass", {{"deviceId", "$device0"}, {"bypassed", true}}}},
         false},
        // T-136: sidechains.
        {"device.setSidechain",
         {{"deviceId", "$device0"}, {"sourceTrackId", "$track1"}},
         {{"track.create", {{"kind", "midi"}}},
          {"track.create", {{"kind", "midi"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "compressor"}}}},
         false},
        {"device.setSidechain",
         {{"deviceId", "$device0"}, {"sourceTrackId", nullptr}},
         {{"track.create", {{"kind", "midi"}}},
          {"track.create", {{"kind", "midi"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "compressor"}}},
          {"device.setSidechain", {{"deviceId", "$device0"}, {"sourceTrackId", "$track1"}}}},
         false},
        // T-041: device parameters (built-in synth level; VibeTestGain's gain, whose VST3 parameter id is JUCE's
        // hash of "gainDb" and the same on every platform).
        {"device.setParameter",
         {{"deviceId", "$device0"}, {"parameterId", "level"}, {"value", -6}},
         {{"track.create", {{"kind", "midi"}}}, {"device.addInstrument", {{"trackId", "$track0"}}}},
         true},
        {"device.setParameter",
         {{"deviceId", "$device0"}, {"parameterId", "894136413"}, {"normalized", 0.25}},
         {{"track.create", {{"kind", "audio"}}},
          {"device.addEffect", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestGain"}}}},
         true},
        // T-042: loading VibeTestSynth's second program ("Quiet") changes its gain parameter.
        {"device.loadPreset",
         {{"deviceId", "$device0"}, {"presetId", "program:1"}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}, {"pluginId", "$plugin:VibeTestSynth"}}}},
         true},
        // T-045: built-in Sampler sounds (AC4): set on an empty sampler, and replaced.
        {"sampler.setSounds",
         {{"deviceId", "$device0"},
          {"sounds", {{{"filePath", importFixturePath()}, {"rootNote", 69}, {"lowNote", 48}, {"highNote", 84}}}}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}, {"pluginId", "sampler"}}}}},
        {"sampler.setSounds",
         {{"deviceId", "$device0"},
          {"sounds",
           {{{"filePath", importFixturePath()}, {"rootNote", 36}, {"lowNote", 36}, {"highNote", 36}},
            {{"filePath", importFixturePath()}, {"rootNote", 38}, {"lowNote", 38}, {"highNote", 38}, {"gainDb", -6}}}}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}, {"pluginId", "sampler"}}},
          {"sampler.setSounds", {{"deviceId", "$device0"}, {"sounds", {{{"filePath", importFixturePath()}}}}}}}},
        // T-147: single sampler sounds.
        {"sampler.addSound",
         {{"deviceId", "$device0"}, {"sound", {{"filePath", importFixturePath()}, {"pan", -0.5}, {"chokeGroup", 2}}}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}, {"pluginId", "sampler"}}},
          {"sampler.setSounds", {{"deviceId", "$device0"}, {"sounds", {{{"filePath", importFixturePath()}}}}}}}},
        {"sampler.addKit",
         {{"deviceId", "$device0"}, {"filePaths", json::array ({importFixturePath(), importFixturePath()})}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}, {"pluginId", "sampler"}}},
          {"sampler.setSounds", {{"deviceId", "$device0"}, {"sounds", {{{"filePath", importFixturePath()}}}}}}}},
        {"sampler.updateSound",
         {{"deviceId", "$device0"},
          {"soundId", "s1"},
          {"name", "Other"},
          {"lowNote", 40},
          {"gainDb", -6},
          {"startSeconds", 0.1},
          {"endSeconds", 0.2}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}, {"pluginId", "sampler"}}},
          {"sampler.setSounds", {{"deviceId", "$device0"}, {"sounds", {{{"filePath", importFixturePath()}}}}}}}},
        {"sampler.removeSound",
         {{"deviceId", "$device0"}, {"soundId", "s1"}},
         {{"track.create", {{"kind", "midi"}}},
          {"device.addInstrument", {{"trackId", "$track0"}, {"pluginId", "sampler"}}},
          {"sampler.setSounds", {{"deviceId", "$device0"}, {"sounds", {{{"filePath", importFixturePath()}}}}}}}},
        // T-016: transport (project state only; play/stop/setPosition are not undoable).
        {"transport.setTempo", {{"tempoBpm", 87.5}}, {}},
        {"transport.setTempo",
         {{"tempoBpm", 640}},
         []
         {
             auto setup = clipWithNotesSetup();
             setup.push_back ({"transport.setLoop", {{"enabled", true}, {"start", 2}, {"length", 6}}});
             return setup;
         }()},
        {"transport.setTimeSignature", {{"numerator", 7}, {"denominator", 8}}, clipWithNotesSetup()},
        {"transport.setLoop", {{"enabled", true}}, {}},
        {"transport.setLoop", {{"start", 3.5}, {"length", 0.25}}, {{"transport.setLoop", {{"enabled", true}}}}},
        // T-047: mixer channel (volume, pan, mute, solo).
        {"mixer.setVolume", {{"trackId", "$track0"}, {"volumeDb", -6}}, audioClipSetup()},
        {"mixer.setVolume", {{"trackId", "$track1"}, {"volumeDb", -100}}, clipWithNotesSetup()},
        {"mixer.setPan", {{"trackId", "$track0"}, {"pan", -1}}, audioClipSetup()},
        {"mixer.setPan",
         {{"trackId", "$track0"}, {"pan", 0}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"mixer.setPan", {{"trackId", "$track0"}, {"pan", 0.5}}});
             return setup;
         }()},
        {"track.setMute", {{"trackId", "$track0"}, {"muted", true}}, audioClipSetup()},
        {"track.setSolo", {{"trackId", "$track1"}, {"soloed", true}}, clipWithNotesSetup()},
        {"track.setSolo",
         {{"trackId", "$track0"}, {"soloed", false}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"track.setSolo", {{"trackId", "$track0"}, {"soloed", true}}});
             setup.push_back ({"track.setMute", {{"trackId", "$track1"}, {"muted", true}}});
             return setup;
         }()},
        // T-071: track input and monitoring (track.setArmed is not undoable). Without an audio device only MIDI
        // inputs exist; the audio channel case is in TrackInputTests.cpp.
        {"track.setInput", {{"trackId", "$track0"}, {"midiInput", "all_midi_in"}}, clipWithNotesSetup()},
        {"track.setMonitor", {{"trackId", "$track1"}, {"monitor", "in"}}, clipWithNotesSetup()},
        // T-048: return tracks and sends.
        {"track.create", {{"kind", "return"}, {"name", "Reverb"}}, audioClipSetup()},
        {"send.add",
         {{"trackId", "$track0"}, {"returnTrackId", "$track2"}, {"levelDb", -6}, {"preFader", true}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"track.create", {{"kind", "return"}}});
             return setup;
         }()},
        {"send.setLevel",
         {{"trackId", "$track0"}, {"returnTrackId", "$track2"}, {"levelDb", -12}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"track.create", {{"kind", "return"}}});
             setup.push_back ({"send.add", {{"trackId", "$track0"}, {"returnTrackId", "$track2"}}});
             return setup;
         }()},
        {"send.remove",
         {{"trackId", "$track0"}, {"returnTrackId", "$track2"}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"track.create", {{"kind", "return"}}});
             setup.push_back ({"send.add", {{"trackId", "$track0"}, {"returnTrackId", "$track2"}, {"levelDb", -3}}});
             return setup;
         }()},
        {"track.delete",
         {{"trackId", "$track2"}},
         []
         {
             auto setup = audioClipSetup();
             setup.push_back ({"track.create", {{"kind", "return"}}});
             setup.push_back ({"send.add", {{"trackId", "$track0"}, {"returnTrackId", "$track2"}}});
             setup.push_back ({"send.add", {{"trackId", "$track1"}, {"returnTrackId", "$track2"}}});
             return setup;
         }()},
        // T-077: automation (track volume, master pan which first adds the master's pan fader, a send level).
        {"automation.setPoints",
         {{"trackId", "$track0"},
          {"target", "volume"},
          {"points", {{{"beat", 0}, {"value", -100}}, {{"beat", 4}, {"value", 0}, {"curve", 0.5}}}}},
         audioClipSetup()},
        {"automation.setPoints",
         {{"trackId", "master"}, {"target", "pan"}, {"points", {{{"beat", 2}, {"value", -0.5}}}}},
         {}},
        {"automation.removePoints",
         {{"trackId", "$track0"}, {"target", "pan"}, {"start", 1}},
         {{"track.create", {{"kind", "midi"}}},
          {"automation.setPoints",
           {{"trackId", "$track0"},
            {"target", "pan"},
            {"points", {{{"beat", 0}, {"value", -1}}, {{"beat", 2}, {"value", 1}}}}}}}},
        {"automation.setEnabled",
         {{"trackId", "$track0"}, {"target", "volume"}, {"enabled", false}},
         {{"track.create", {{"kind", "audio"}}},
          {"automation.setPoints",
           {{"trackId", "$track0"}, {"target", "volume"}, {"points", {{{"beat", 1}, {"value", -6}}}}}}}},
        // T-138: a rack with two layers (see also RackTests.cpp).
        {"rack.create",
         {{"trackId", "$track0"}},
         {{"track.create", {{"kind", "midi"}}}, {"device.addInstrument", {{"trackId", "$track0"}}}}},
        {"layer.add", {{"trackId", "$track0"}, {"index", 0}}, rackSetup()},
        {"layer.remove", {{"layerId", "$layer0"}}, rackSetup()},
        {"layer.move", {{"layerId", "$layer0"}, {"index", 1}}, rackSetup()},
        {"layer.duplicate", {{"layerId", "$layer0"}}, rackSetup()},
        {"layer.update", {{"layerId", "$layer1"}, {"name", "Renamed"}}, rackSetup()},
        // T-028: several commands as one undo step.
        {"edit.batch",
         json{{"commands",
               json::array (
                   {json{{"method", "clip.move"}, {"params", json{{"clipId", "$clip0"}, {"start", 8}}}},
                    json{{"method", "notes.transpose"}, {"params", json{{"clipId", "$clip0"}, {"semitones", 2}}}},
                    json{{"method", "track.rename"}, {"params", json{{"trackId", "$track1"}, {"name", "B"}}}}})}},
         clipWithNotesSetup()},
    };
}

/** Replaces "$track<N>", "$clip<N>" and "$note<N>" string values anywhere in `params` (see UndoCase). */
json resolveTrackRefs (CommandDispatcher& dispatcher, json params)
{
    const auto tracks = call (dispatcher, "project.get").at ("tracks");
    json clips = json::array();
    json devices = json::array();
    json layers = json::array();
    for (const auto& track : tracks)
    {
        for (const auto& layer : track.value ("layers", json::array()))
            layers.push_back (layer);
        for (const auto& clip : track.at ("clips"))
            clips.push_back (clip);
        for (const auto& device : track.at ("devices"))
            devices.push_back (device);
    }

    const std::function<void (json&)> resolve = [&] (json& value)
    {
        if (value.is_object() || value.is_array())
        {
            for (auto& child : value)
                resolve (child);
            return;
        }
        if (!value.is_string())
            return;

        const auto text = value.get<std::string>();
        if (text.rfind ("$track", 0) == 0)
            value = tracks.at (std::stoul (text.substr (6))).at ("id");
        else if (text.rfind ("$clip", 0) == 0)
            value = clips.at (std::stoul (text.substr (5))).at ("id");
        else if (text.rfind ("$layer", 0) == 0)
            value = layers.at (std::stoul (text.substr (6))).at ("id");
        else if (text.rfind ("$device", 0) == 0)
            value = devices.at (std::stoul (text.substr (7))).at ("id");
        else if (text.rfind ("$plugin:", 0) == 0)
        {
            const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
            for (const auto& plugin : plugins)
                if (plugin.at ("name") == text.substr (8))
                    value = plugin.at ("id");
            REQUIRE (value != text);
        }
        else if (text.rfind ("$note", 0) == 0)
            value = call (dispatcher, "notes.list", {{"clipId", clips.at (0).at ("id")}})
                        .at ("notes")
                        .at (std::stoul (text.substr (5)))
                        .at ("id");
    };
    resolve (params);
    return params;
}
} // namespace

TEST_CASE ("T-005 AC1 dispatching an unknown command returns error unknown_command", "[commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    for (const auto* method : {"no.such.command", "", "project.GET", "track.create.extra"})
    {
        const auto result = dispatcher.dispatch (method, json::object());
        INFO (method << " -> " << describe (result));
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::unknownCommand);
        CHECK (result.toJson().at ("error").at ("code") == "unknown_command");
        CHECK_FALSE (result.error().message.empty());
    }
}

TEST_CASE ("T-005 AC2 project.new then project.get returns an empty project at 120 BPM in 4/4", "[commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    const auto created = call (dispatcher, "project.new");
    const auto project = call (dispatcher, "project.get");

    auto expected = json::parse (R"({"tempoBpm":120.0,"timeSignature":{"numerator":4,"denominator":4},
            "loop":{"enabled":false,"start":0.0,"length":16.0},"tracks":[],
            "master":{"id":"master","devices":[],"volumeDb":0.0,"pan":0.0,"automation":[]},"dirty":false})"); // T-049
    expected["audioFolder"] = project.at ("audioFolder"); // T-210: a temporary folder with a random name
    CHECK (project == expected);
    CHECK (project.dump() ==
           R"({"audioFolder":)" + project.at ("audioFolder").dump() +
               R"(,"dirty":false,"loop":{"enabled":false,"length":16.0,"start":0.0},)"
               R"("master":{"automation":[],"devices":[],"id":"master","pan":0.0,"volumeDb":0.0},"tempoBpm":120.0,)"
               R"("timeSignature":{"denominator":4,"numerator":4},"tracks":[]})");
    CHECK (created.at ("project") == project);

    // The typed result parses back into the schema type.
    const auto typed = project.get<vibe::schema::Project>();
    CHECK (typed.tracks.empty());
}

TEST_CASE ("T-005 AC2 project.new applies optional tempo and time signature", "[commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    call (dispatcher, "project.new", {{"tempoBpm", 98.5}, {"timeSignature", {{"numerator", 7}, {"denominator", 8}}}});
    const auto project = call (dispatcher, "project.get");
    CHECK (project.at ("tempoBpm") == 98.5);
    CHECK (project.at ("timeSignature") == json ({{"numerator", 7}, {"denominator", 8}}));

    // A second project.new replaces the project with defaults and clears undo history.
    registerTestCommands (dispatcher);
    call (dispatcher, "test.setTempo", {{"bpm", 150.0}});
    call (dispatcher, "project.new");
    CHECK (call (dispatcher, "project.get").at ("tempoBpm") == 120.0);
    CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));
}

TEST_CASE ("T-005 AC3 any undoable command followed by edit.undo restores project.get byte-for-byte",
           "[commands][undo]")
{
    for (const auto& undoCase : undoCases())
    {
        DYNAMIC_SECTION (undoCase.method << " " << undoCase.params.dump() << " (setup: " << undoCase.setup.size()
                                         << ")")
        {
            vibe::test::TestEngine testEngine;
            CommandDispatcher dispatcher (testEngine.engine());
            registerTestCommands (dispatcher);

            // Between commands the message loop runs, as in the engine serving RPC: asynchronous Tracktion
            // work triggered by a command must not show up as an extra undo step (each projectJson() is a
            // project.get, which is what the RPC server runs for its project.changed notification).
            using vibe::test::pumpMessageLoop;

            if (undoCase.testPlugins)
                prepareTestPlugins (dispatcher);
            call (dispatcher, "project.new");
            pumpMessageLoop();
            for (const auto& [method, params] : undoCase.setup)
            {
                call (dispatcher, method, resolveTrackRefs (dispatcher, params));
                projectJson (dispatcher);
                pumpMessageLoop();
            }

            const auto before = projectJson (dispatcher);

            call (dispatcher, undoCase.method, resolveTrackRefs (dispatcher, undoCase.params));
            const auto after = projectJson (dispatcher);
            REQUIRE (after != before); // the command really changed the project
            pumpMessageLoop();
            CHECK (projectJson (dispatcher) == after);

            const auto undo = call (dispatcher, "edit.undo");
            CHECK (undo.at ("applied") == true);
            CHECK (undo.at ("description") == undoCase.method);
            CHECK (projectJson (dispatcher) == before);
            pumpMessageLoop();
            CHECK (projectJson (dispatcher) == before);

            // Redo re-applies the same change.
            const auto redo = call (dispatcher, "edit.redo");
            CHECK (redo.at ("applied") == true);
            CHECK (redo.at ("description") == undoCase.method);
            CHECK (projectJson (dispatcher) == after);
            pumpMessageLoop();
            CHECK (projectJson (dispatcher) == after);

            // Still exactly one step: undo once more returns to `before`, and nothing else is left in between.
            CHECK (call (dispatcher, "edit.undo").at ("description") == undoCase.method);
            CHECK (projectJson (dispatcher) == before);
        }
    }
}

TEST_CASE ("T-005 AC3 every undoable schema command has an undo test case", "[commands][undo]")
{
    std::vector<std::string> covered;
    for (const auto& undoCase : undoCases())
        covered.push_back (undoCase.method);

    for (const auto& info : vibe::schema::commandRegistry)
    {
        if (!info.undoable)
            continue;
        INFO ("Add an AC3 undo case for undoable command " << info.name);
        CHECK (std::find (covered.begin(), covered.end(), info.name) != covered.end());
    }
}

TEST_CASE ("T-005 each undoable command is exactly one undo step", "[commands][undo]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);
    call (dispatcher, "project.new");

    const auto initial = projectJson (dispatcher);
    call (dispatcher, "test.setTempo", {{"bpm", 100.0}});
    const auto afterFirst = projectJson (dispatcher);
    call (dispatcher, "test.setTempo", {{"bpm", 110.0}});

    CHECK (call (dispatcher, "edit.undo").at ("applied") == true);
    CHECK (projectJson (dispatcher) == afterFirst);
    CHECK (call (dispatcher, "edit.undo").at ("applied") == true);
    CHECK (projectJson (dispatcher) == initial);

    // Nothing left: undo reports applied=false without a description.
    CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));
    CHECK (projectJson (dispatcher) == initial);

    CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
    CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
    CHECK (call (dispatcher, "edit.redo") == json ({{"applied", false}}));
}

TEST_CASE ("T-005 a failing undoable command is rolled back and leaves no undo step", "[commands][undo]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);
    call (dispatcher, "project.new");
    call (dispatcher, "test.setTempo", {{"bpm", 100.0}});
    const auto before = projectJson (dispatcher);

    const auto result = dispatcher.dispatch ("test.failAfterChange", json::object());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::internalError);
    CHECK (projectJson (dispatcher) == before);

    // The previous command is still the one undo would revert.
    const auto undo = call (dispatcher, "edit.undo");
    CHECK (undo.at ("description") == "test.setTempo");
}

TEST_CASE ("T-005 a non-undoable command cannot merge changes into the previous undo step", "[commands][undo]")
{
    using vibe::commands::CommandContext;
    using vibe::commands::CommandSpec;

    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);

    // Buggy test-only handler: declared non-undoable but changes the Edit through its UndoManager.
    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.nonUndoableSetTempo", false},
                                               [] (CommandContext& context, const json& params)
                                               {
                                                   auto& edit = context.requireProject().edit();
                                                   edit.tempoSequence.getTempo (0)->setBpm (
                                                       params.at ("bpm").get<double>());
                                                   return json::object();
                                               }));

    call (dispatcher, "project.new");
    const auto initial = projectJson (dispatcher);
    call (dispatcher, "test.setTempo", {{"bpm", 100.0}});
    const auto afterUndoable = projectJson (dispatcher);

    const auto result = dispatcher.dispatch ("test.nonUndoableSetTempo", {{"bpm", 140.0}});
    INFO (describe (result));
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::internalError);
    CHECK (projectJson (dispatcher) == afterUndoable); // its change was reverted

    // Non-undoable queries between undoable commands leave the undo history alone.
    call (dispatcher, "project.get");

    // Undo still reverts exactly the undoable command, nothing more and nothing less.
    const auto undo = call (dispatcher, "edit.undo");
    CHECK (undo.at ("description") == "test.setTempo");
    CHECK (projectJson (dispatcher) == initial);
    CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));

    CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
    CHECK (projectJson (dispatcher) == afterUndoable);
    CHECK (call (dispatcher, "edit.redo") == json ({{"applied", false}}));
}

TEST_CASE ("T-005 every schema command has a handler", "[commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    for (const auto& info : vibe::schema::commandRegistry)
    {
        INFO ("Missing handler for schema command " << info.name);
        CHECK (dispatcher.hasHandler (info.name));
    }

    // Built-in handlers are exactly the schema commands.
    std::vector<std::string> schemaNames;
    for (const auto& info : vibe::schema::commandRegistry)
        schemaNames.emplace_back (info.name);
    CHECK (dispatcher.registeredCommands() == schemaNames);
}

TEST_CASE ("T-005 errors are structured results, never exceptions", "[commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    SECTION ("no_project before project.new")
    {
        for (const auto* method : {"project.get", "edit.undo", "edit.redo"})
        {
            const auto result = dispatcher.dispatch (method);
            INFO (method << " -> " << describe (result));
            REQUIRE_FALSE (result.ok());
            CHECK (result.error().code == ErrorCode::noProject);
        }
    }

    SECTION ("invalid_params names the JSON path")
    {
        const auto wrongType = dispatcher.dispatch ("project.new", {{"tempoBpm", "fast"}});
        REQUIRE_FALSE (wrongType.ok());
        CHECK (wrongType.error().code == ErrorCode::invalidParams);
        CHECK (wrongType.error().data.at ("path") == "params.tempoBpm");

        const auto outOfRange = dispatcher.dispatch ("project.new", {{"tempoBpm", 5}});
        REQUIRE_FALSE (outOfRange.ok());
        CHECK (outOfRange.error().code == ErrorCode::invalidParams);

        const auto nested = dispatcher.dispatch ("project.new", {{"timeSignature", {{"numerator", 4}}}});
        REQUIRE_FALSE (nested.ok());
        CHECK (nested.error().data.at ("path") == "params.timeSignature");

        const auto badDenominator =
            dispatcher.dispatch ("project.new", {{"timeSignature", {{"numerator", 4}, {"denominator", 3}}}});
        REQUIRE_FALSE (badDenominator.ok());
        CHECK (badDenominator.error().data.at ("path") == "params.timeSignature.denominator");

        const auto unknownProperty = dispatcher.dispatch ("project.new", {{"extra", 1}});
        REQUIRE_FALSE (unknownProperty.ok());
        CHECK (unknownProperty.error().code == ErrorCode::invalidParams);

        const auto notAnObject = dispatcher.dispatch ("project.new", json::array ({1, 2}));
        REQUIRE_FALSE (notAnObject.ok());
        CHECK (notAnObject.error().data.at ("path") == "params");

        // Failed project.new does not open a project.
        CHECK (dispatcher.dispatch ("project.get").error().code == ErrorCode::noProject);
    }

    SECTION ("custom handler exceptions become internal_error or invalid_params")
    {
        using vibe::commands::CommandContext;
        using vibe::commands::CommandSpec;
        REQUIRE (dispatcher.registerCustomCommand (
            CommandSpec{"test.throwInt", false, vibe::commands::ProjectRequirement::none},
            [] (CommandContext&, const json&) -> json { throw 42; }));
        REQUIRE (dispatcher.registerCustomCommand (
            CommandSpec{"test.needsBpm", false, vibe::commands::ProjectRequirement::none},
            [] (CommandContext&, const json& params) { return json (params.at ("bpm").get<double>()); }));

        CHECK (dispatcher.dispatch ("test.throwInt").error().code == ErrorCode::internalError);
        CHECK (dispatcher.dispatch ("test.needsBpm").error().code == ErrorCode::invalidParams);
        CHECK (dispatcher.dispatch ("test.needsBpm", {{"bpm", 1.5}}).value() == 1.5);

        // Schema command names and duplicates cannot be registered as custom commands.
        CHECK_FALSE (dispatcher.registerCustomCommand (CommandSpec{"test.needsBpm"}, {}));
    }
}

// ---------------------------------------------------------------------------------------------------------------
// T-034: unsaved-changes flag (`dirty` in project.get) and edit.getHistory.

namespace
{
bool isDirty (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").at ("dirty").get<bool>();
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}
} // namespace

TEST_CASE ("T-034 AC3 dirty is false after project.new, save and open and true after every undoable command",
           "[commands][undo][dirty]")
{
    for (const auto& undoCase : undoCases())
    {
        DYNAMIC_SECTION (undoCase.method << " " << undoCase.params.dump() << " (setup: " << undoCase.setup.size()
                                         << ")")
        {
            vibe::test::TestEngine testEngine;
            vibe::test::TempDir dir;
            CommandDispatcher dispatcher (testEngine.engine());
            registerTestCommands (dispatcher);
            using vibe::test::pumpMessageLoop;

            if (undoCase.testPlugins)
                prepareTestPlugins (dispatcher);
            CHECK (call (dispatcher, "project.new").at ("project").at ("dirty") == false);
            CHECK_FALSE (isDirty (dispatcher));
            for (const auto& [method, params] : undoCase.setup)
            {
                call (dispatcher, method, resolveTrackRefs (dispatcher, params));
                CHECK (isDirty (dispatcher));
                pumpMessageLoop();
            }

            const auto folder = dir.file ("dirty.vibe");
            call (dispatcher, "project.save", {{"path", pathOf (folder)}});
            CHECK_FALSE (isDirty (dispatcher));
            pumpMessageLoop();

            call (dispatcher, undoCase.method, resolveTrackRefs (dispatcher, undoCase.params));
            CHECK (isDirty (dispatcher));
            pumpMessageLoop();
            CHECK (isDirty (dispatcher));

            // Undo back to the saved state is clean again (Ableton-like); redo is a change again.
            call (dispatcher, "edit.undo");
            CHECK_FALSE (isDirty (dispatcher));
            call (dispatcher, "edit.redo");
            CHECK (isDirty (dispatcher));

            // Saving the changed project, opening it and a new project are all clean.
            call (dispatcher, "project.save");
            CHECK_FALSE (isDirty (dispatcher));
            pumpMessageLoop();
            call (dispatcher, "project.new");
            CHECK_FALSE (isDirty (dispatcher));
            CHECK (call (dispatcher, "project.open", {{"path", pathOf (folder)}}).at ("project").at ("dirty") == false);
            pumpMessageLoop();
            CHECK_FALSE (isDirty (dispatcher));
        }
    }
}

TEST_CASE ("T-034 AC3 dirty follows the undo position relative to the save point", "[commands][undo][dirty]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);
    call (dispatcher, "project.new");

    call (dispatcher, "test.setTempo", {{"bpm", 100.0}});
    call (dispatcher, "test.setTempo", {{"bpm", 110.0}});
    call (dispatcher, "project.save", {{"path", pathOf (dir.file ("point.vibe"))}});
    CHECK_FALSE (isDirty (dispatcher));

    SECTION ("undo before the save point is dirty; redo back to it is clean")
    {
        call (dispatcher, "edit.undo");
        CHECK (isDirty (dispatcher));
        call (dispatcher, "edit.undo");
        CHECK (isDirty (dispatcher));
        call (dispatcher, "edit.redo");
        CHECK (isDirty (dispatcher));
        call (dispatcher, "edit.redo");
        CHECK_FALSE (isDirty (dispatcher));
    }

    SECTION ("a new step after undoing past the save point drops the save point")
    {
        call (dispatcher, "edit.undo");
        call (dispatcher, "test.setTempo", {{"bpm", 120.0}});
        CHECK (isDirty (dispatcher));
        call (dispatcher, "edit.undo"); // the state before the saved step
        CHECK (isDirty (dispatcher));
        CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
        CHECK (isDirty (dispatcher));
    }

    SECTION ("failing and no-op commands do not make the project dirty")
    {
        CHECK_FALSE (dispatcher.dispatch ("test.failAfterChange").ok());
        CHECK_FALSE (isDirty (dispatcher));
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 110.0}}); // unchanged tempo: no undo step
        CHECK_FALSE (isDirty (dispatcher));
        call (dispatcher, "edit.batch", {{"commands", json::array()}});
        CHECK_FALSE (isDirty (dispatcher));
    }

    SECTION ("transport playback and position are not unsaved changes")
    {
        call (dispatcher, "transport.setPosition", {{"position", 4.0}});
        call (dispatcher, "transport.play");
        call (dispatcher, "transport.stop");
        CHECK_FALSE (isDirty (dispatcher));
    }

    SECTION ("nothing to undo or redo changes nothing")
    {
        call (dispatcher, "project.new");
        CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));
        CHECK (call (dispatcher, "edit.redo") == json ({{"applied", false}}));
        CHECK_FALSE (isDirty (dispatcher));
    }
}

TEST_CASE ("T-034 AC3 opening a legacy audio project (no proxyAllowed flag) is not dirty", "[commands][dirty][project]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", importFixturePath()}, {"start", 0}});
    const auto folder = dir.file ("legacy.vibe");
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});

    // As written before T-022: the audio clip has no proxyAllowed="0"; project.open sets it without undo.
    const auto editFile = folder.getChildFile ("project.tracktionedit");
    const auto text = editFile.loadFileAsString();
    REQUIRE (text.contains ("proxyAllowed=\"0\""));
    REQUIRE (editFile.replaceWithText (text.replace ("proxyAllowed=\"0\"", "")));

    call (dispatcher, "project.new");
    CHECK (call (dispatcher, "project.open", {{"path", pathOf (folder)}}).at ("project").at ("dirty") == false);
    vibe::test::pumpMessageLoop();
    CHECK_FALSE (isDirty (dispatcher));
    CHECK (call (dispatcher, "edit.getHistory") == json ({{"canUndo", false}, {"canRedo", false}}));
}

TEST_CASE ("T-034 edit.getHistory reports what undo and redo would do", "[commands][undo]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    CHECK (dispatcher.dispatch ("edit.getHistory").error().code == ErrorCode::noProject);
    CHECK_FALSE (dispatcher.isMutating ("edit.getHistory"));

    call (dispatcher, "project.new");
    CHECK (call (dispatcher, "edit.getHistory") == json ({{"canUndo", false}, {"canRedo", false}}));

    call (dispatcher, "track.create", {{"kind", "midi"}});
    vibe::test::pumpMessageLoop();
    call (dispatcher, "edit.batch",
          {{"label", "Rename track"},
           {"commands",
            json::array (
                {json{{"method", "track.rename"},
                      {"params", json{{"trackId", call (dispatcher, "project.get").at ("tracks").at (0).at ("id")},
                                      {"name", "Lead"}}}}})}});
    CHECK (call (dispatcher, "edit.getHistory") ==
           json ({{"canUndo", true}, {"canRedo", false}, {"undoDescription", "Rename track"}}));

    call (dispatcher, "edit.undo");
    CHECK (call (dispatcher, "edit.getHistory") == json ({{"canUndo", true},
                                                          {"canRedo", true},
                                                          {"undoDescription", "track.create"},
                                                          {"redoDescription", "Rename track"}}));
    call (dispatcher, "edit.undo");
    CHECK (call (dispatcher, "edit.getHistory") ==
           json ({{"canUndo", false}, {"canRedo", true}, {"redoDescription", "track.create"}}));
}

TEST_CASE ("T-034 review 1 a failed command does not bring back redo steps an earlier command dropped",
           "[commands][undo][dirty][batch]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);
    using vibe::test::pumpMessageLoop;

    // The reviewer's sequence: undo, then a new step drops the redo history (JUCE stashes it), then save.
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "One"}}).at ("track").at ("id");
    pumpMessageLoop();
    call (dispatcher, "track.rename", {{"trackId", track}, {"name", "A"}});
    pumpMessageLoop();
    call (dispatcher, "edit.undo");
    pumpMessageLoop();
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Two"}});
    pumpMessageLoop();
    call (dispatcher, "project.save", {{"path", pathOf (dir.file ("stash.vibe"))}});
    pumpMessageLoop();
    const auto history = call (dispatcher, "edit.getHistory");
    CHECK (history.at ("canRedo") == false);
    const auto saved = projectJson (dispatcher);

    // The history is exactly as before the failure: nothing to redo, project unchanged and clean.
    const auto checkHistoryAsBefore = [&]
    {
        pumpMessageLoop();
        CHECK (call (dispatcher, "edit.getHistory") == history);
        CHECK (call (dispatcher, "edit.redo") == json ({{"applied", false}}));
        pumpMessageLoop();
        CHECK (projectJson (dispatcher) == saved);
        CHECK_FALSE (isDirty (dispatcher));

        // Undo and redo still walk the real history, and dirty follows them.
        call (dispatcher, "edit.undo");
        pumpMessageLoop();
        CHECK (isDirty (dispatcher));
        CHECK (call (dispatcher, "edit.getHistory").at ("redoDescription") == "track.create");
        CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
        pumpMessageLoop();
        CHECK (projectJson (dispatcher) == saved);
        CHECK_FALSE (isDirty (dispatcher));
        CHECK (call (dispatcher, "edit.redo") == json ({{"applied", false}}));
        CHECK (projectJson (dispatcher) == saved);
    };

    SECTION ("failing edit.batch")
    {
        const auto result = dispatcher.dispatch (
            "edit.batch",
            {{"commands",
              json::array ({json{{"method", "track.rename"}, {"params", json{{"trackId", track}, {"name", "B"}}}},
                            json{{"method", "clip.move"}, {"params", json{{"clipId", "nope"}, {"start", 1}}}}})}});
        CHECK_FALSE (result.ok());
        checkHistoryAsBefore();
    }

    SECTION ("failing single command")
    {
        CHECK_FALSE (dispatcher.dispatch ("test.failAfterChange").ok());
        checkHistoryAsBefore();
    }
}
