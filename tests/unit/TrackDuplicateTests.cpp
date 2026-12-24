// T-124: track.duplicate, track.setColor and commands on several tracks at once.
// AC1: a copy of a track with a VST3 plugin, sampler, sends and automation renders like the original.
// AC3: moving, deleting, muting, soloing and arming several tracks in one call or batch, one undo step where undoable.
// Also: groups (nested), place of the copies, new ids, return tracks, limits, save/open, version.diff, clip colours.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/ParameterGestures.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double renderRate = 48000.0;

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

float peakOf (const juce::AudioBuffer<float>& buffer)
{
    return buffer.getMagnitude (0, buffer.getNumSamples());
}

float maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    float diff = 0.0f;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            diff = std::max (diff, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
    return diff;
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};

    explicit Fixture (vibe::AudioDeviceMode audioDevice = vibe::AudioDeviceMode::none)
        : testEngine (audioDevice)
    {
        run ("project.new");
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        pumpMessageLoop (5);
        return result.value();
    }

    /** The command fails with `code` and changes nothing. */
    json refused (std::string_view method, const json& params, ErrorCode code)
    {
        const auto before = run ("project.get");
        const auto steps = undoSteps();
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        CHECK (run ("project.get") == before);
        CHECK (undoSteps() == steps);
        return result.error().data;
    }

    void batch (const std::string& method, const std::vector<json>& params)
    {
        json commands = json::array();
        for (const auto& p : params)
            commands.push_back ({{"method", method}, {"params", p}});
        run ("edit.batch", {{"commands", commands}});
    }

    void scanTestPlugins()
    {
        dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        run ("plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
    }

    std::string pluginId (const std::string& name)
    {
        const auto plugins = run ("plugins.list").at ("plugins");
        for (const auto& plugin : plugins)
            if (plugin.at ("name") == name)
                return plugin.at ("id");
        FAIL ("no plugin " << name);
        return {};
    }

    std::string create (const std::string& kind, const std::string& name)
    {
        return run ("track.create", {{"kind", kind}, {"name", name}}).at ("track").at ("id");
    }

    std::string group (const std::vector<std::string>& ids, const std::string& name)
    {
        return run ("track.group", {{"trackIds", ids}, {"name", name}}).at ("group").at ("id");
    }

    std::string addDevice (const std::string& command, const std::string& trackId, const std::string& plugin)
    {
        return run (command, {{"trackId", trackId}, {"pluginId", plugin}}).at ("device").at ("id");
    }

    std::string wav (const std::string& name, double frequency)
    {
        const auto file = testEngine.tempDir().file (juce::String (name) + ".wav");
        REQUIRE (
            vibe::test::writeWav (file, vibe::test::sineBuffer (0.5, frequency, renderRate, 1, 0.25f), renderRate, 32));
        return pathOf (file);
    }

    std::string sineTrack (const std::string& name, double frequency)
    {
        const auto id = create ("audio", name);
        run ("clip.importAudio", {{"trackId", id}, {"filePath", wav (name, frequency)}, {"start", 0}});
        return id;
    }

    void automate (const std::string& trackId, const std::string& target, double from, double to)
    {
        run ("automation.setPoints", {{"trackId", trackId},
                                      {"target", target},
                                      {"points", {{{"beat", 0}, {"value", from}}, {{"beat", 2}, {"value", to}}}}});
    }

    json tracks() { return run ("track.list").at ("tracks"); }

    json track (const std::string& id)
    {
        for (const auto& t : tracks())
            if (t.at ("id") == id)
                return t;
        FAIL ("no track " << id);
        return {};
    }

    /** The tracks as "name" or "parent/name", top to bottom. */
    std::vector<std::string> outline()
    {
        const auto all = tracks();
        std::vector<std::string> result;
        for (const auto& t : all)
        {
            std::string prefix;
            for (const auto& other : all)
                if (t.contains ("parentId") && other.at ("id") == t.at ("parentId"))
                    prefix = other.at ("name").get<std::string>() + "/";
            result.push_back (prefix + t.at ("name").get<std::string>());
        }
        return result;
    }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }

    juce::AudioBuffer<float> render()
    {
        const vibe::test::TempDir folder;
        const auto file = folder.file ("render.wav");
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (1.0));
        const auto result = vibe::renderToWav (*dispatcher.context().project(), range, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        pumpMessageLoop (5);
        return buffer;
    }
};

using Outline = std::vector<std::string>;

/** Every id in a track: its own, its clips', its devices'. */
std::vector<std::string> idsOf (const json& track)
{
    std::vector<std::string> ids{track.at ("id")};
    for (const auto* list : {"clips", "devices"})
        for (const auto& item : track.at (list))
            ids.push_back (item.at ("id"));
    return ids;
}

/** The track as text with every id of `ids` replaced by its place in the list, also inside automation targets. */
std::string withoutIds (const json& track, const std::vector<std::string>& ids)
{
    auto text = juce::String (track.dump());
    for (std::size_t i = 0; i < ids.size(); ++i)
        text = text.replace (juce::String (ids[i]), "<" + juce::String (static_cast<int> (i)) + ">");
    return text.toStdString();
}

/** Same contents, no id in common. */
void checkIsCopy (const json& copy, const json& original)
{
    const auto copyIds = idsOf (copy);
    const auto originalIds = idsOf (original);
    CHECK (withoutIds (copy, copyIds) == withoutIds (original, originalIds));
    for (const auto& id : copyIds)
        CHECK (std::find (originalIds.begin(), originalIds.end(), id) == originalIds.end());
}
} // namespace

TEST_CASE ("T-124 AC1 a copied track with a VST3 plugin, sampler, sends and automation renders like the original",
           "[tracks][duplicate][render][vst3]")
{
    Fixture f;
    f.scanTestPlugins();
    const auto lead = f.create ("midi", "Lead");
    const auto below = f.create ("audio", "Below");
    const auto room = f.create ("return", "Room");
    f.addDevice ("device.addEffect", room, "delay");

    const auto sampler = f.addDevice ("device.addInstrument", lead, "sampler");
    f.run ("sampler.setSounds",
           {{"deviceId", sampler},
            {"sounds",
             {{{"filePath", f.wav ("low", 220.0)}, {"rootNote", 60}, {"lowNote", 0}, {"highNote", 63}},
              {{"filePath", f.wav ("high", 550.0)}, {"rootNote", 67}, {"lowNote", 64}, {"highNote", 127}}}}});
    const auto gain = f.addDevice ("device.addEffect", lead, f.pluginId ("VibeTestGain"));
    const auto gain2 = f.addDevice ("device.addEffect", lead, f.pluginId ("VibeTestGain"));
    std::string gainParameter;
    const auto parameters = f.run ("device.listParameters", {{"deviceId", gain}}).at ("parameters");
    for (const auto& parameter : parameters)
        if (parameter.at ("name") == "Gain")
            gainParameter = parameter.at ("id");
    f.run ("device.setParameter", {{"deviceId", gain}, {"parameterId", gainParameter}, {"value", -6}});
    f.run ("device.setParameter", {{"deviceId", gain2}, {"parameterId", gainParameter}, {"value", -3}});
    f.automate (lead, "device:" + gain2 + ":" + gainParameter, 0.6, 0.9);
    const auto clip = f.run ("clip.createMidi", {{"trackId", lead}, {"start", 0}, {"length", 2}}).at ("clip").at ("id");
    f.run ("notes.add",
           {{"clipId", clip},
            {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 1}}, {{"pitch", 67}, {"start", 0.5}, {"length", 1}}}}});
    f.run ("send.add", {{"trackId", lead}, {"returnTrackId", room}, {"levelDb", -9}, {"preFader", true}});
    f.automate (lead, "send:" + room, -20, 0);
    f.automate (lead, "volume", -12, 0);
    f.run ("mixer.setVolume", {{"trackId", lead}, {"volumeDb", -4}});
    f.run ("mixer.setPan", {{"trackId", lead}, {"pan", -0.5}});
    f.run ("track.setColor", {{"trackId", lead}, {"color", "#3fa9f5"}});
    f.run ("track.setInput", {{"trackId", lead}, {"midiInput", "all_midi_in"}});
    f.run ("track.setMonitor", {{"trackId", lead}, {"monitor", "in"}});

    const auto original = f.track (lead);
    const auto expected = f.render();
    REQUIRE (peakOf (expected) > 0.01f);
    f.run ("track.setArmed", {{"trackId", lead}, {"armed", true}});

    const auto steps = f.undoSteps();
    const auto copies = f.run ("track.duplicate", {{"trackIds", {lead}}}).at ("tracks");
    REQUIRE (copies.size() == 1);
    CHECK (f.undoSteps() == steps + 1);
    CHECK (f.outline() == Outline{"Lead", "Lead", "Below", "Room"});
    const std::string copy = copies.at (0).at ("id");
    CHECK (f.tracks().at (1) == copies.at (0));
    CHECK (copies.at (0).at ("armed") == false);
    CHECK (f.track (lead).at ("armed") == true);
    checkIsCopy (copies.at (0), original);
    CHECK (copies.at (0).at ("automation").size() == 3);

    // Both are twice as loud; the copy alone is the original.
    auto doubled = expected;
    doubled.applyGain (2.0f);
    CHECK (maxDifference (f.render(), doubled) < 1.0e-5f);
    f.run ("track.setMute", {{"trackId", lead}, {"muted", true}});
    CHECK (maxDifference (f.render(), expected) < 1.0e-6f);

    SECTION ("the copy is independent")
    {
        const std::string copiedGain = copies.at (0).at ("devices").at (1).at ("id");
        f.run ("device.setParameter", {{"deviceId", copiedGain}, {"parameterId", gainParameter}, {"value", -30}});
        f.run ("send.setLevel", {{"trackId", copy}, {"returnTrackId", room}, {"levelDb", -40}});
        f.run ("sampler.setSounds",
               {{"deviceId", copies.at (0).at ("devices").at (0).at ("id")}, {"sounds", json::array()}});
        CHECK (peakOf (f.render()) < 1.0e-6f);
        f.run ("track.setMute", {{"trackId", lead}, {"muted", false}});
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
    }
    SECTION ("undo, redo, save and open")
    {
        f.run ("edit.undo");
        const auto both = f.tracks();
        f.run ("edit.undo");
        CHECK (f.outline() == Outline{"Lead", "Below", "Room"});
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
        f.run ("edit.redo");
        CHECK (f.tracks() == both);
        f.run ("edit.redo"); // the mute
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);

        f.run ("track.setArmed", {{"trackId", lead}, {"armed", false}});
        const auto saved = f.tracks();
        const auto path = pathOf (f.testEngine.tempDir().file ("Copy.vibe"));
        f.run ("project.save", {{"path", path}});
        f.run ("project.open", {{"path", path}});
        CHECK (f.tracks() == saved);
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
    }
    SECTION ("a copy of the copy, and the original deleted")
    {
        f.run ("track.delete", {{"trackId", lead}});
        const auto second = f.run ("track.duplicate", {{"trackIds", {copy}}}).at ("tracks").at (0).at ("id");
        f.run ("track.delete", {{"trackId", copy}});
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
        CHECK (f.tracks().at (0).at ("id") == second);
    }
}

TEST_CASE ("T-124 a copy has the command values of parameters while automation plays others",
           "[tracks][duplicate][automation][vst3]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    f.scanTestPlugins();
    const auto id = f.sineTrack ("A", 440.0);
    const auto gain = f.addDevice ("device.addEffect", id, f.pluginId ("VibeTestGain"));
    const std::string parameter =
        f.run ("device.listParameters", {{"deviceId", gain}}).at ("parameters").at (0).at ("id");
    f.run ("device.setParameter", {{"deviceId", gain}, {"parameterId", parameter}, {"normalized", 0.25}});
    const auto target = "device:" + gain + ":" + parameter;
    if (GENERATE (false, true))
        f.automate (id, target, 0.9, 0.9);
    else // Tracktion treats a curve with a single point differently
        f.run ("automation.setPoints",
               {{"trackId", id}, {"target", target}, {"points", {{{"beat", 0}, {"value", 0.9}}}}});
    f.run ("transport.play");
    pumpMessageLoop (300);

    const auto copy = f.run ("track.duplicate", {{"trackIds", {id}}}).at ("tracks").at (0);
    const std::string copied = copy.at ("devices").at (0).at ("id");
    for (const auto& device : {gain, copied})
    {
        const auto value = f.run ("device.getParameter", {{"deviceId", device}, {"parameterId", parameter}});
        CHECK (std::abs (value.at ("parameter").at ("normalized").get<double>() - 0.25) < 1.0e-4);
    }
    const auto pointsOf = [&f, &parameter] (const std::string& track, const std::string& device)
    {
        return f.run ("automation.get", {{"trackId", track}, {"target", "device:" + device + ":" + parameter}})
            .at ("lane")
            .at ("points");
    };
    CHECK (pointsOf (id, gain).at (0).at ("value") == 0.9);
    CHECK (pointsOf (copy.at ("id"), copied) == pointsOf (id, gain));
    f.run ("transport.stop");
}

TEST_CASE ("T-124 a hosted plugin that reports its values keeps the command value of an automated parameter",
           "[tracks][duplicate][automation][vst3]")
{
    // The order behind a rare CI failure, forced: automation has set the plugin to 0.9, then the plugin tells the host
    // that its values changed (JUCE's plugins do so after their state was set, as in a copy).
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    f.scanTestPlugins();
    const auto id = f.sineTrack ("A", 440.0);
    const auto gain = f.addDevice ("device.addEffect", id, f.pluginId ("VibeTestGain"));
    auto& edit = f.dispatcher.context().project()->edit();
    auto& plugin = *vibe::model::findDevice (edit, gain)->plugin;
    const auto parameter = vibe::model::hostedDeviceParameters (plugin).at (0);
    const json address = {{"deviceId", gain}, {"parameterId", parameter.id}};
    const auto target = "device:" + gain + ":" + parameter.id;
    const auto reported = [&]
    { return f.run ("device.getParameter", address).at ("parameter").at ("normalized").get<double>(); };
    const auto is = [] (double value, double expected) { return std::abs (value - expected) < 1.0e-4; };
    const auto pluginGets = [&] (double expected)
    {
        for (int i = 0; i < 500 && !is (parameter.parameter->getValue(), expected); ++i)
            pumpMessageLoop (10);
        return is (parameter.parameter->getValue(), expected);
    };

    auto command = address;
    command["normalized"] = 0.25;
    f.run ("device.setParameter", command);
    json points = {{{"beat", 0}, {"value", 0.9}}};
    if (GENERATE (false, true)) // Tracktion treats a curve with a single point differently
        points.push_back ({{"beat", 2}, {"value", 0.9}});
    CAPTURE (points.size());
    f.run ("automation.setPoints", {{"trackId", id}, {"target", target}, {"points", points}});
    f.run ("transport.play");
    REQUIRE (pluginGets (0.9));
    CHECK (is (reported(), 0.25));
    const auto automation = f.track (id).at ("automation");

    SECTION ("all values at once")
    {
        dynamic_cast<tracktion::ExternalPlugin&> (plugin).getAudioPluginInstance()->updateHostDisplay (
            juce::AudioProcessorListener::ChangeDetails().withProgramChanged (true));
        pumpMessageLoop (100);
        CHECK (is (reported(), 0.25));
    }
    SECTION ("one value")
    {
        parameter.parameter->sendValueChangedMessageToListeners (parameter.parameter->getValue());
        pumpMessageLoop (100);
        CHECK (is (reported(), 0.25));
    }
    SECTION ("a value of its own: the automation takes the parameter back")
    {
        parameter.parameter->setValueNotifyingHost (0.1f);
        CHECK (pluginGets (0.9));
        pumpMessageLoop (100);
        CHECK (is (parameter.parameter->getValue(), 0.9));
        CHECK (is (reported(), 0.25));
    }
    SECTION ("a drag in the plugin's window sets the command value, and undo restores it")
    {
        // As the engine does when the window reports the end of the drag.
        parameter.parameter->setValueNotifyingHost (0.6f);
        f.run ("device.setParameter",
               vibe::commands::parameterGestureCommand (f.dispatcher.context(), {gain, parameter.id, 0.9f, 0.6f}));
        CHECK (is (reported(), 0.6));
        f.run ("edit.undo");
        CHECK (is (reported(), 0.25));
        CHECK (pluginGets (0.9));
    }
    SECTION ("switched off, the plugin's own changes count")
    {
        f.run ("automation.setEnabled", {{"trackId", id}, {"target", target}, {"enabled", false}});
        parameter.parameter->setValueNotifyingHost (0.7f);
        pumpMessageLoop (100);
        CHECK (is (reported(), 0.7));
        f.run ("device.setParameter", {{"deviceId", gain}, {"parameterId", parameter.id}, {"normalized", 0.25}});
        f.run ("automation.setEnabled", {{"trackId", id}, {"target", target}, {"enabled", true}});
    }
    CHECK (f.track (id).at ("automation") == automation);
    f.run ("transport.stop");
    f.run ("automation.removePoints", {{"trackId", id}, {"target", target}});
    CHECK (is (reported(), 0.25));
    CHECK (is (parameter.parameter->getValue(), 0.25));

    // Without automation the plugin's own changes count, as before.
    parameter.parameter->setValueNotifyingHost (0.4f);
    pumpMessageLoop (100);
    CHECK (is (reported(), 0.4));
}

TEST_CASE ("T-124 automation keeps a hosted parameter whose id equals an item id", "[tracks][duplicate][automation]")
{
    // Hosted parameters are numbered; a plugin with more than 1000 of them has numbers that are also item ids.
    Fixture f;
    const auto id = f.create ("audio", "A");
    f.addDevice ("device.addEffect", id, "delay");
    auto& edit = f.dispatcher.context().project()->edit();
    auto plugin = vibe::model::findTrack (edit, id)->state.getChildWithName (tracktion::IDs::PLUGIN);
    juce::ValueTree curve (tracktion::IDs::AUTOMATIONCURVE);
    curve.setProperty (tracktion::IDs::paramID, juce::String (id), nullptr);
    plugin.appendChild (curve, nullptr);

    const std::string copy = f.run ("track.duplicate", {{"trackIds", {id}}}).at ("tracks").at (0).at ("id");
    const auto copied = vibe::model::findTrack (edit, copy)
                            ->state.getChildWithName (tracktion::IDs::PLUGIN)
                            .getChildWithName (tracktion::IDs::AUTOMATIONCURVE);
    REQUIRE (copied.isValid());
    CHECK (copied[tracktion::IDs::paramID].toString() == juce::String (id));
}

TEST_CASE ("T-124 a group is copied with everything in it, also nested", "[tracks][duplicate][groups][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto c = f.sineTrack ("C", 880.0);
    f.create ("audio", "D");
    const auto inner = f.group ({a, b}, "Inner");
    const auto outer = f.group ({inner, c}, "Outer");
    const auto compressor = f.addDevice ("device.addEffect", inner, "compressor");
    f.run ("device.setParameter", {{"deviceId", compressor}, {"parameterId", "threshold"}, {"value", -30.0}});
    f.automate (inner, "device:" + compressor + ":threshold", 0.2, 0.8);
    f.run ("mixer.setVolume", {{"trackId", outer}, {"volumeDb", -6}});
    f.run ("track.setMute", {{"trackId", b}, {"muted", true}});
    const auto originals = f.tracks();
    const auto expected = f.render();
    const auto steps = f.undoSteps();

    SECTION ("the outer group; its tracks in the list are not copied twice")
    {
        const auto copies = f.run ("track.duplicate", {{"trackIds", {a, outer, inner}}}).at ("tracks");
        CHECK (f.undoSteps() == steps + 1);
        CHECK (f.outline() == Outline{"Outer", "Outer/Inner", "Inner/A", "Inner/B", "Outer/C", "Outer", "Outer/Inner",
                                      "Inner/A", "Inner/B", "Outer/C", "D"});
        REQUIRE (copies.size() == 5);
        for (std::size_t i = 0; i < copies.size(); ++i)
        {
            auto copy = copies.at (i);
            auto original = originals.at (i);
            CHECK (copy.contains ("parentId") == original.contains ("parentId"));
            copy.erase ("parentId");
            original.erase ("parentId");
            checkIsCopy (copy, original);
        }
        CHECK (copies.at (1).at ("parentId") == copies.at (0).at ("id"));
        CHECK (copies.at (2).at ("parentId") == copies.at (1).at ("id"));
        CHECK (copies.at (4).at ("parentId") == copies.at (0).at ("id"));

        f.run ("track.setMute", {{"trackId", outer}, {"muted", true}});
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
        f.run ("edit.undo");
        f.run ("edit.undo");
        CHECK (f.tracks() == originals);
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
    }
    SECTION ("a group inside a group stays in it, directly behind the original")
    {
        f.run ("track.duplicate", {{"trackIds", {inner}}});
        CHECK (f.outline() == Outline{"Outer", "Outer/Inner", "Inner/A", "Inner/B", "Outer/Inner", "Inner/A", "Inner/B",
                                      "Outer/C", "D"});
    }
}

TEST_CASE ("T-124 the copy of a nested group has its own sends and automation (T-123)",
           "[tracks][duplicate][groups][sends][automation][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto c = f.sineTrack ("C", 880.0);
    const auto room = f.create ("return", "Room");
    f.addDevice ("device.addEffect", room, "delay");
    const auto inner = f.group ({a, b}, "Inner");
    const auto outer = f.group ({inner, c}, "Outer");
    f.run ("send.add", {{"trackId", inner}, {"returnTrackId", room}, {"levelDb", -6}, {"preFader", true}});
    f.run ("send.add", {{"trackId", outer}, {"returnTrackId", room}, {"levelDb", -9}});
    f.automate (inner, "send:" + room, -30, 0);
    f.automate (inner, "volume", -20, 0);
    f.automate (outer, "volume", 0, -20);
    f.automate (outer, "pan", -1, 1);
    f.automate (a, "volume", -12, 0);
    f.run ("track.setColor", {{"trackId", inner}, {"color", "#3FA9F5"}});
    const auto originals = f.tracks();
    const auto expected = f.render();
    REQUIRE (peakOf (expected) > 0.01f);
    const auto path = pathOf (f.testEngine.tempDir().file ("Copy.vibe"));
    f.run ("project.save", {{"path", path}});
    f.run ("version.save", {{"name", "before"}});
    const auto steps = f.undoSteps();

    const auto copies = f.run ("track.duplicate", {{"trackIds", {outer}}}).at ("tracks");
    CHECK (f.undoSteps() == steps + 1);
    REQUIRE (copies.size() == 5);
    for (std::size_t i = 0; i < copies.size(); ++i)
    {
        auto copy = copies.at (i);
        auto original = originals.at (i);
        copy.erase ("parentId");
        original.erase ("parentId");
        checkIsCopy (copy, original);
    }
    const std::string outerCopy = copies.at (0).at ("id");
    const std::string innerCopy = copies.at (1).at ("id");
    CHECK (copies.at (0).at ("sends").size() == 1);
    CHECK (copies.at (0).at ("automation").size() == 2);
    CHECK (copies.at (1).at ("sends").size() == 1);
    CHECK (copies.at (1).at ("automation").size() == 2);
    auto doubled = expected;
    doubled.applyGain (2.0f);
    CHECK (maxDifference (f.render(), doubled) < 1.0e-5f);

    SECTION ("the copy alone sounds like the original, also after save and open")
    {
        f.run ("track.delete", {{"trackId", outer}});
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
        const auto saved = f.tracks();
        f.run ("project.save");
        f.run ("project.open", {{"path", path}});
        CHECK (f.tracks() == saved);
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
    }
    SECTION ("automation and sends of the copy change only the copy")
    {
        f.automate (outerCopy, "volume", -100, -100);
        f.automate (innerCopy, "send:" + room, -100, -100);
        for (std::size_t i = 0; i < originals.size(); ++i)
            CHECK (f.track (originals.at (i).at ("id")) == originals.at (i));
        CHECK (maxDifference (f.render(), expected) < 1.0e-4f);
        f.run ("send.remove", {{"trackId", innerCopy}, {"returnTrackId", room}});
        CHECK (f.track (inner) == originals.at (1));
    }
    SECTION ("automation and sends of the original change only the original")
    {
        f.automate (outer, "volume", -100, -100);
        f.automate (inner, "send:" + room, -100, -100);
        CHECK (f.track (outerCopy) == copies.at (0));
        CHECK (f.track (innerCopy) == copies.at (1));
        CHECK (maxDifference (f.render(), expected) < 1.0e-4f);
    }
    SECTION ("moved and copied again, undo and redo")
    {
        f.run ("track.move", {{"trackId", innerCopy}, {"index", 1}, {"parentId", outer}});
        CHECK (f.outline() == Outline{"Outer", "Outer/Inner", "Inner/A", "Inner/B", "Outer/Inner", "Inner/A", "Inner/B",
                                      "Outer/C", "Outer", "Outer/C", "Room"});
        const auto moved = f.tracks();
        const auto again = f.run ("track.duplicate", {{"trackIds", {innerCopy, inner}}}).at ("tracks");
        REQUIRE (again.size() == 6);
        CHECK (again.at (0).at ("parentId") == outer);
        CHECK (again.at (3).at ("parentId") == outer);
        CHECK (again.at (0).at ("automation").size() == 2);
        CHECK (again.at (3).at ("sends").size() == 1);
        CHECK (f.outline().size() == moved.size() + 6);
        const auto all = f.tracks();
        for (int i = 0; i < 3; ++i)
            f.run ("edit.undo");
        CHECK (f.tracks() == originals);
        CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
        for (int i = 0; i < 3; ++i)
            f.run ("edit.redo");
        CHECK (f.tracks() == all);
    }
    SECTION ("version.diff lists five new tracks and nothing else")
    {
        f.run ("project.save");
        f.run ("version.save", {{"name", "after"}});
        const auto changes = f.run ("version.diff", {{"from", "v1"}, {"to", "v2"}}).at ("changes");
        CHECK (changes.size() == 5);
        for (const auto& change : changes)
            CHECK (change.at ("kind") == "trackAdded");
    }
}

TEST_CASE ("T-124 copies of looped clips loop like the originals", "[tracks][duplicate][render]")
{
    Fixture f;
    const auto audio = f.sineTrack ("Audio", 440.0);
    const std::string audioClip = f.track (audio).at ("clips").at (0).at ("id");
    const auto midi = f.create ("midi", "Midi");
    f.addDevice ("device.addInstrument", midi, "synth");
    const std::string midiClip =
        f.run ("clip.createMidi", {{"trackId", midi}, {"start", 0}, {"length", 0.5}}).at ("clip").at ("id");
    f.run ("notes.add", {{"clipId", midiClip}, {"notes", {{{"pitch", 72}, {"start", 0.1}, {"length", 0.2}}}}});
    const auto once = f.render();
    for (const auto& clip : {audioClip, midiClip})
    {
        // The loop starts inside the content, so the clip starts in the middle of a repeat.
        f.run ("clip.setLoop", {{"clipId", clip}, {"enabled", true}, {"loopStart", 0.05}, {"loopLength", 0.4}});
        f.run ("clip.resize", {{"clipId", clip}, {"length", 2}});
    }
    const auto originals = f.tracks();
    const auto expected = f.render();
    REQUIRE (maxDifference (expected, once) > 0.01f);

    const auto copies = f.run ("track.duplicate", {{"trackIds", {audio, midi}}}).at ("tracks");
    REQUIRE (copies.size() == 2);
    for (std::size_t i = 0; i < copies.size(); ++i)
    {
        CHECK (copies.at (i).at ("clips").at (0).contains ("loop"));
        checkIsCopy (copies.at (i), originals.at (i));
    }
    f.batch ("track.delete", {{{"trackId", audio}}, {{"trackId", midi}}});
    CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
}

TEST_CASE ("T-124 copies of several tracks go together behind the last of them, per group", "[tracks][duplicate]")
{
    Fixture f;
    std::vector<std::string> ids;
    for (const auto* name : {"A", "B", "C", "D", "E"})
        ids.push_back (f.create ("audio", name));

    SECTION ("without groups, in any order and with repeats")
    {
        const auto steps = f.undoSteps();
        const auto copies = f.run ("track.duplicate", {{"trackIds", {ids[3], ids[0], ids[1], ids[0]}}}).at ("tracks");
        CHECK (f.outline() == Outline{"A", "B", "C", "D", "A", "B", "D", "E"});
        CHECK (f.undoSteps() == steps + 1);
        REQUIRE (copies.size() == 3);
        CHECK (copies.at (2) == f.tracks().at (6));
        f.run ("edit.undo");
        CHECK (f.outline() == Outline{"A", "B", "C", "D", "E"});
    }
    SECTION ("tracks in different groups stay in theirs")
    {
        f.group ({ids[1], ids[2]}, "G");
        f.run ("track.duplicate", {{"trackIds", {ids[0], ids[1], ids[4]}}});
        CHECK (f.outline() == Outline{"A", "G", "G/B", "G/B", "G/C", "D", "E", "A", "E"});
    }
}

TEST_CASE ("T-124 the copy of a return track has a bus of its own", "[tracks][duplicate][sends][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto room = f.create ("return", "Room");
    f.run ("mixer.setVolume", {{"trackId", a}, {"volumeDb", -100}});
    f.run ("send.add", {{"trackId", a}, {"returnTrackId", room}, {"levelDb", 0}, {"preFader", true}});
    const auto expected = f.render();
    REQUIRE (peakOf (expected) > 0.1f);

    // The copied track sends to the original return track; nothing sends to the copied one.
    const auto copies = f.run ("track.duplicate", {{"trackIds", {a, room}}}).at ("tracks");
    CHECK (f.outline() == Outline{"A", "Room", "A", "Room"});
    REQUIRE (copies.at (0).at ("sends").size() == 1);
    CHECK (copies.at (0).at ("sends").at (0).at ("returnTrackId") == room);
    f.run ("track.setMute", {{"trackId", room}, {"muted", true}});
    CHECK (peakOf (f.render()) < 1.0e-6f);

    f.run ("send.remove", {{"trackId", a}, {"returnTrackId", room}});
    f.run ("send.add",
           {{"trackId", a}, {"returnTrackId", copies.at (1).at ("id")}, {"levelDb", 0}, {"preFader", true}});
    CHECK (maxDifference (f.render(), expected) < 1.0e-6f);
}

TEST_CASE ("T-124 track.duplicate checks its params and the track limit", "[tracks][duplicate]")
{
    Fixture f;
    const auto a = f.create ("audio", "A");
    CHECK (f.refused ("track.duplicate", {{"trackIds", json::array()}}, ErrorCode::invalidParams).at ("path") ==
           "params.trackIds");
    CHECK (f.refused ("track.duplicate", {{"trackIds", {a, "master"}}}, ErrorCode::invalidParams).at ("path") ==
           "params.trackIds[1]");
    f.refused ("track.duplicate", {{"trackIds", {a, "999999"}}}, ErrorCode::trackNotFound);

    const auto limit = vibe::model::maxArrangementTracks (f.dispatcher.context().project()->edit());
    const auto g = f.group ({a}, "G");
    std::vector<json> creations (static_cast<std::size_t> (limit - 3), {{"kind", "audio"}});
    for (std::size_t done = 0; done < creations.size(); done += 200)
        f.batch ("track.create",
                 {creations.begin() + static_cast<std::ptrdiff_t> (done),
                  creations.begin() + static_cast<std::ptrdiff_t> (std::min (done + 200, creations.size()))});
    REQUIRE (static_cast<int> (f.tracks().size()) == limit - 1);
    CHECK (f.refused ("track.duplicate", {{"trackIds", {g}}}, ErrorCode::limitExceeded).at ("what") == "tracks");
    f.run ("track.duplicate", {{"trackIds", {a}}}); // room for one
}

TEST_CASE ("T-124 track.setColor", "[tracks][color]")
{
    Fixture f;
    const auto a = f.create ("midi", "A");
    const auto newClip = [&f] (const std::string& id, double start) -> json
    { return f.run ("clip.createMidi", {{"trackId", id}, {"start", start}, {"length", 1}}).at ("clip"); };
    const auto before = newClip (a, 0);
    CHECK_FALSE (f.track (a).contains ("color"));
    const auto path = pathOf (f.testEngine.tempDir().file ("Color.vibe"));
    f.run ("project.save", {{"path", path}});
    f.run ("version.save", {{"name", "base"}});

    const auto steps = f.undoSteps();
    CHECK (f.run ("track.setColor", {{"trackId", a}, {"color", "#808a12"}}).at ("track").at ("color") == "#808A12");
    f.run ("track.setColor", {{"trackId", a}, {"color", "#808A12"}}); // unchanged: no step
    CHECK (f.undoSteps() == steps + 1);
    CHECK (f.track (a).at ("clips").at (0) == before); // existing clips keep their colour
    CHECK (newClip (a, 2).at ("color") == "#808A12");
    f.run ("edit.undo");

    f.run ("project.save");
    f.run ("version.save", {{"name", "colored"}});
    const auto diff = f.run ("version.diff", {{"from", "v1"}, {"to", "v2"}});
    REQUIRE (diff.at ("changes").size() == 1);
    CHECK (diff.at ("changes").at (0).at ("kind") == "trackColor");
    CHECK (diff.at ("changes").at (0).at ("toText") == "#808A12");
    CHECK_FALSE (diff.at ("changes").at (0).contains ("fromText"));

    f.run ("project.open", {{"path", path}});
    CHECK (f.track (a).at ("color") == "#808A12");
    const auto g = f.group ({a}, "G");
    f.run ("track.setColor", {{"trackId", g}, {"color", "#000000"}});
    CHECK (f.track (g).at ("color") == "#000000");
    f.run ("edit.undo");
    CHECK_FALSE (f.track (g).contains ("color"));
    f.run ("edit.redo");

    CHECK (f.refused ("track.setColor", {{"trackId", a}, {"color", "red"}}, ErrorCode::invalidParams).at ("path") ==
           "params.color");
    f.refused ("track.setColor", {{"trackId", "master"}, {"color", "#FFFFFF"}}, ErrorCode::invalidParams);
    f.refused ("track.setColor", {{"trackId", "999999"}, {"color", "#FFFFFF"}}, ErrorCode::trackNotFound);

    const auto audio = f.create ("audio", "Audio");
    f.run ("track.setColor", {{"trackId", audio}, {"color", "#123456"}});
    const auto imported =
        f.run ("clip.importAudio", {{"trackId", audio}, {"filePath", f.wav ("x", 440.0)}, {"start", 0}});
    CHECK (imported.at ("clip").at ("color") == "#123456");
}

TEST_CASE ("T-124 AC3 several tracks are moved, deleted, muted and soloed in one batch and one undo step",
           "[tracks][batch][undo]")
{
    Fixture f;
    std::vector<std::string> ids;
    for (const auto* name : {"A", "B", "C", "D"})
        ids.push_back (f.sineTrack (name, 440.0));
    const auto before = f.tracks();
    const auto steps = f.undoSteps();
    const std::vector<std::string> selected{ids[0], ids[1], ids[3]};
    const auto forSelected = [&] (const json& extra)
    {
        std::vector<json> params;
        for (const auto& id : selected)
        {
            params.push_back (extra);
            params.back()["trackId"] = id;
        }
        return params;
    };

    SECTION ("track.setMute")
    {
        f.batch ("track.setMute", forSelected ({{"muted", true}}));
        for (const auto& id : ids)
            CHECK (f.track (id).at ("muted") == (id != ids[2]));
    }
    SECTION ("track.setSolo")
    {
        f.batch ("track.setSolo", forSelected ({{"soloed", true}}));
        for (const auto& id : ids)
            CHECK (f.track (id).at ("soloed") == (id != ids[2]));
    }
    SECTION ("track.delete")
    {
        f.batch ("track.delete", forSelected (json::object()));
        CHECK (f.outline() == Outline{"C"});
    }
    SECTION ("track.move: A and B behind D, one after the other")
    {
        f.batch ("track.move", {{{"trackId", ids[0]}, {"index", 3}}, {{"trackId", ids[1]}, {"index", 3}}});
        CHECK (f.outline() == Outline{"C", "D", "A", "B"});
    }
    SECTION ("track.setColor")
    {
        f.batch ("track.setColor", forSelected ({{"color", "#112233"}}));
        CHECK (f.track (ids[3]).at ("color") == "#112233");
    }
    CHECK (f.undoSteps() == steps + 1);
    const auto after = f.tracks();
    f.run ("edit.undo");
    CHECK (f.tracks() == before);
    f.run ("edit.redo");
    CHECK (f.tracks() == after);
}

TEST_CASE ("T-124 AC3 tracks and groups are moved into a nested group, muted and deleted in one batch each",
           "[tracks][batch][undo][groups]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 550.0);
    const auto c = f.sineTrack ("C", 660.0);
    const auto d = f.sineTrack ("D", 770.0);
    const auto pair = f.group ({b}, "Pair");
    const auto inner = f.group ({c}, "Inner");
    const auto outer = f.group ({inner}, "Outer");
    REQUIRE (f.outline() == Outline{"A", "Pair", "Pair/B", "Outer", "Outer/Inner", "Inner/C", "D"});
    const auto before = f.tracks();
    const auto steps = f.undoSteps();

    SECTION ("track.move")
    {
        // Down, in display order, each to the block's last place; the group brings its track along.
        f.batch ("track.move", {{{"trackId", a}, {"index", 5}, {"parentId", inner}},
                                {{"trackId", pair}, {"index", 4}, {"parentId", inner}}});
        CHECK (f.outline() == Outline{"Outer", "Outer/Inner", "Inner/C", "Inner/A", "Inner/Pair", "Pair/B", "D"});
    }
    SECTION ("track.setMute")
    {
        f.batch ("track.setMute", {{{"trackId", pair}, {"muted", true}}, {{"trackId", outer}, {"muted", true}}});
        CHECK (f.track (outer).at ("muted") == true);
        CHECK (f.track (c).at ("muted") == false);
    }
    SECTION ("track.delete")
    {
        f.batch ("track.delete", {{{"trackId", a}}, {{"trackId", outer}}});
        CHECK (f.outline() == Outline{"Pair", "Pair/B", "D"});
    }
    CHECK (f.undoSteps() == steps + 1);
    const auto after = f.tracks();
    f.run ("edit.undo");
    CHECK (f.tracks() == before);
    f.run ("edit.redo");
    CHECK (f.tracks() == after);
}

TEST_CASE ("T-124 track.setArmed arms tracks in nested groups, and refuses the groups", "[tracks][inputs][groups]")
{
    Fixture f;
    std::vector<std::string> ids;
    for (const auto* name : {"A", "B"})
    {
        ids.push_back (f.create ("midi", name));
        f.run ("track.setInput", {{"trackId", ids.back()}, {"midiInput", "all_midi_in"}});
    }
    const auto inner = f.group ({ids[0]}, "Inner");
    const auto outer = f.group ({inner, ids[1]}, "Outer");

    const auto path = [&f] (const json& trackIds)
    {
        return f.refused ("track.setArmed", {{"trackIds", trackIds}, {"armed", true}}, ErrorCode::invalidParams)
            .at ("path");
    };
    CHECK (path ({ids[0], inner}) == "params.trackIds[1]");
    CHECK (path ({outer, ids[1]}) == "params.trackIds[0]");

    f.run ("track.setArmed", {{"trackIds", ids}, {"armed", true}});
    const auto copies = f.run ("track.duplicate", {{"trackIds", {outer}}}).at ("tracks");
    REQUIRE (copies.size() == 4);
    for (const auto& copy : copies)
        CHECK (copy.at ("armed") == false);
    f.run ("track.move", {{"trackId", inner}, {"index", 0}, {"parentId", nullptr}});
    for (const auto& id : ids)
        CHECK (f.track (id).at ("armed") == true);
}

TEST_CASE ("T-124 AC3 track.setArmed arms several tracks in one call, all or none", "[tracks][inputs]")
{
    Fixture f;
    std::vector<std::string> ids;
    for (const auto* name : {"A", "B", "C"})
        ids.push_back (f.create ("midi", name));
    for (const auto& id : {ids[0], ids[1]})
        f.run ("track.setInput", {{"trackId", id}, {"midiInput", "all_midi_in"}});
    const auto steps = f.undoSteps();

    const auto armed = f.run ("track.setArmed", {{"trackIds", {ids[1], ids[0], ids[1]}}, {"armed", true}});
    CHECK_FALSE (armed.contains ("track"));
    REQUIRE (armed.at ("tracks").size() == 2);
    CHECK (armed.at ("tracks").at (0) == f.track (ids[1]));
    CHECK (f.track (ids[0]).at ("armed") == true);
    CHECK (f.track (ids[1]).at ("armed") == true);
    f.run ("track.setArmed", {{"trackIds", ids}, {"armed", false}});
    CHECK (f.track (ids[0]).at ("armed") == false);
    CHECK (f.undoSteps() == steps);

    const auto path = [&f] (const json& params)
    { return f.refused ("track.setArmed", params, ErrorCode::invalidParams).at ("path"); };
    CHECK (path ({{"trackIds", ids}, {"armed", true}}) == "params.trackIds[2]"); // C has no input
    CHECK (path ({{"trackIds", {ids[0], "master"}}, {"armed", true}}) == "params.trackIds[1]");
    CHECK (path ({{"trackIds", json::array()}, {"armed", true}}) == "params.trackIds");
    CHECK (path ({{"armed", true}}) == "params.trackId");
    CHECK (path ({{"trackId", ids[0]}, {"trackIds", {ids[1]}}, {"armed", true}}) == "params.trackId");
}
