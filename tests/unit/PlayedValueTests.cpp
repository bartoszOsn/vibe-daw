// T-211: values that automation plays never become a hosted plugin's command values.
// AC1: a plugin that reports the played values, in the order behind the failure on CI; 100 copies of a track during
//      playback. (There is no command that copies a single device.)
// AC2: project.save, version.save and device.loadPreset (with undo and redo) during playback.
// Also: a drag in the plugin's window during playback.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/ParameterGestures.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/PluginEditors.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cmath>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double commandValue = 0.25;
constexpr double playedValue = 0.9;

bool is (double value, double expected)
{
    return std::abs (value - expected) < 1.0e-4;
}

/** An engine that plays in real time, the test plugins and a new project. */
struct Fixture
{
    vibe::test::TestEngine testEngine{vibe::AudioDeviceMode::nullRealtime};
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir presetRoot;

    Fixture()
    {
        dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        dispatcher.context().vst3PresetRoots() = {presetRoot.path()};
        run ("plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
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

    std::string pluginId (const std::string& name)
    {
        const auto plugins = run ("plugins.list").at ("plugins");
        for (const auto& plugin : plugins)
            if (plugin.at ("name") == name)
                return plugin.at ("id");
        FAIL ("no plugin " << name);
        return {};
    }

    std::string create (const std::string& kind)
    {
        return run ("track.create", {{"kind", kind}, {"name", "A"}}).at ("track").at ("id");
    }

    std::string addDevice (const std::string& command, const std::string& trackId, const std::string& plugin)
    {
        return run (command, {{"trackId", trackId}, {"pluginId", plugin}}).at ("device").at ("id");
    }

    json track (const std::string& id)
    {
        const auto tracks = run ("track.list").at ("tracks");
        for (const auto& t : tracks)
            if (t.at ("id") == id)
                return t;
        FAIL ("no track " << id);
        return {};
    }

    tracktion::ExternalPlugin& plugin (const std::string& deviceId)
    {
        const auto location = vibe::model::findDevice (dispatcher.context().project()->edit(), deviceId);
        REQUIRE (location.has_value());
        return dynamic_cast<tracktion::ExternalPlugin&> (*location->plugin);
    }

    /** The value the plugin itself has for its first parameter. */
    double pluginValue (const std::string& deviceId)
    {
        return vibe::model::hostedDeviceParameters (plugin (deviceId)).at (0).parameter->getValue();
    }

    /** Waits until the plugin has the value; false after 5 s. */
    bool pluginGets (const std::string& deviceId, double expected)
    {
        for (int i = 0; i < 500 && !is (pluginValue (deviceId), expected); ++i)
            pumpMessageLoop (10);
        return is (pluginValue (deviceId), expected);
    }
};

json point (double beat, double value)
{
    return {{"beat", beat}, {"value", value}};
}

enum class Curve
{
    singlePoint, // Tracktion plays it without a stream
    constant,
    steps // between the command value and another one, 8 steps per second for 100 s
};

json pointsOf (Curve curve)
{
    json points = json::array ({point (0, playedValue)});
    if (curve == Curve::constant)
        points.push_back (point (2, playedValue));
    if (curve == Curve::steps)
        for (int step = 1; step < 800; ++step)
        {
            points.push_back (point (step * 0.25 - 0.01, step % 2 == 1 ? playedValue : commandValue));
            points.push_back (point (step * 0.25, step % 2 == 1 ? commandValue : playedValue));
        }
    return points;
}

/** A track with one device, whose only parameter is set to 0.25 and automated. */
struct Automated
{
    Fixture& f;
    std::string track;
    std::string device;
    std::string parameter;
    json points;

    Automated (Fixture& fixture, const std::string& pluginName, Curve curve)
        : f (fixture)
        , points (pointsOf (curve))
    {
        const auto instrument = pluginName == "VibeTestSynth";
        track = f.create (instrument ? "midi" : "audio");
        device = f.addDevice (instrument ? "device.addInstrument" : "device.addEffect", track, f.pluginId (pluginName));
        parameter = vibe::model::hostedDeviceParameters (f.plugin (device)).at (0).id;
        set (commandValue);
        setPoints();
    }

    void set (double value)
    {
        f.run ("device.setParameter", {{"deviceId", device}, {"parameterId", parameter}, {"normalized", value}});
    }

    void setPoints()
    {
        f.run ("automation.setPoints",
               {{"trackId", track}, {"target", "device:" + device + ":" + parameter}, {"points", points}});
    }

    void removePoints()
    {
        f.run ("automation.removePoints", {{"trackId", track}, {"target", "device:" + device + ":" + parameter}});
    }

    double reported() { return reported (device); }

    double reported (const std::string& deviceId)
    {
        return f.run ("device.getParameter", {{"deviceId", deviceId}, {"parameterId", parameter}})
            .at ("parameter")
            .at ("normalized")
            .get<double>();
    }

    /** The command value is `expected`, also for the plugin once the automation is gone. */
    void checkCommandValue (double expected)
    {
        CHECK (is (reported(), expected));
        removePoints();
        CHECK (is (reported(), expected));
        CHECK (is (f.pluginValue (device), expected));
    }
};

const char* nameOf (Curve curve)
{
    return curve == Curve::singlePoint ? "single point" : curve == Curve::constant ? "constant" : "steps";
}
} // namespace

TEST_CASE ("T-211 AC1 a hosted plugin that reports its values keeps the command value of an automated parameter",
           "[duplicate][automation][vst3]")
{
    // The order behind a rare CI failure, forced: automation has set the plugin to 0.9, then the plugin tells the host
    // that its values changed (JUCE's plugins do so after their state was set, as in a copy).
    Fixture f;
    const auto id = f.create ("audio");
    const auto gain = f.addDevice ("device.addEffect", id, f.pluginId ("VibeTestGain"));
    auto& edit = f.dispatcher.context().project()->edit();
    auto& plugin = *vibe::model::findDevice (edit, gain)->plugin;
    const auto parameter = vibe::model::hostedDeviceParameters (plugin).at (0);
    const json address = {{"deviceId", gain}, {"parameterId", parameter.id}};
    const auto target = "device:" + gain + ":" + parameter.id;
    const auto reported = [&]
    { return f.run ("device.getParameter", address).at ("parameter").at ("normalized").get<double>(); };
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

TEST_CASE ("T-211 AC1 100 copies of a track during playback have the command value", "[duplicate][automation][vst3]")
{
    Fixture f;
    Automated a (f, "VibeTestGain", Curve::steps);
    f.run ("transport.play");
    REQUIRE (f.pluginGets (a.device, playedValue));

    int wrong = 0;
    int whileOtherValuePlayed = 0;
    for (int i = 0; i < 100; ++i)
    {
        pumpMessageLoop (i % 13); // anywhere between two steps
        whileOtherValuePlayed += is (f.pluginValue (a.device), commandValue) ? 0 : 1;
        const auto copy = f.run ("track.duplicate", {{"trackIds", {a.track}}}).at ("tracks").at (0);
        const std::string copied = copy.at ("devices").at (0).at ("id");
        const auto lane =
            f.run ("automation.get", {{"trackId", copy.at ("id")}, {"target", "device:" + copied + ":" + a.parameter}});
        if (!is (a.reported (copied), commandValue) || lane.at ("lane").at ("points").size() != a.points.size())
            ++wrong;
        f.run ("edit.undo");
    }
    CHECK (wrong == 0);
    CHECK (whileOtherValuePlayed > 10);
    CHECK (f.run ("transport.get").at ("playing") == true);
    f.run ("transport.stop");
    a.checkCommandValue (commandValue);
}

TEST_CASE ("T-211 AC1 the command value is stored even if automation plays the same value", "[automation][vst3]")
{
    // The plugin's chunk is written before the values are compared, or lags behind: it can hold another value.
    Fixture f;
    Automated a (f, "VibeTestGain", Curve::singlePoint);
    a.points = json::array ({point (0, commandValue)});
    a.setPoints();
    REQUIRE (f.pluginGets (a.device, commandValue));
    auto& plugin = f.plugin (a.device);
    juce::ValueTree target (tracktion::IDs::PLUGIN);
    vibe::model::writeCurrentPluginState (plugin, target);
    const auto* stored = target[tracktion::IDs::parameters].getBinaryData();
    REQUIRE (stored != nullptr);
    juce::MemoryInputStream stream (*stored, false);
    CHECK (stream.readString().isNotEmpty());
    CHECK (is (stream.readFloat(), commandValue));
    CHECK (stream.isExhausted());

    a.removePoints();
    vibe::model::writeCurrentPluginState (plugin, target);
    CHECK_FALSE (target.hasProperty (tracktion::IDs::parameters));
}

TEST_CASE ("T-211 AC2 projects and versions saved during playback have the command value",
           "[automation][project][versions][vst3]")
{
    const auto curve = GENERATE (Curve::singlePoint, Curve::constant, Curve::steps);
    CAPTURE (nameOf (curve));
    Fixture f;
    Automated a (f, "VibeTestGain", curve);
    vibe::test::TempDir dir;
    const auto pathOf = [&dir] (int i)
    { return dir.file ("Take" + juce::String (i) + ".vibe").getFullPathName().toStdString(); };
    constexpr int saves = 10;

    f.run ("transport.play");
    REQUIRE (f.pluginGets (a.device, playedValue));
    for (int i = 0; i < saves; ++i)
    {
        pumpMessageLoop (17 * (i % 7));
        f.run ("project.save", {{"path", pathOf (i)}});
    }
    std::vector<std::string> versions;
    for (int i = 0; i < saves; ++i)
    {
        pumpMessageLoop (17 * (i % 7));
        // Every version needs a change.
        f.run ("transport.setTempo", {{"tempoBpm", 100.0 + i}});
        versions.push_back (f.run ("version.save", {{"name", "take"}}).at ("version").at ("id"));
    }
    CHECK (f.run ("transport.get").at ("playing") == true);
    f.run ("transport.stop");
    CHECK (is (a.reported(), commandValue));

    const auto automation = f.track (a.track).at ("automation");
    for (const auto& version : versions)
    {
        CAPTURE (version);
        f.run ("version.switch", {{"id", version}});
        CHECK (f.track (a.track).at ("automation") == automation);
        a.checkCommandValue (commandValue);
        f.run ("edit.undo");
    }
    for (int i = 0; i < saves; ++i)
    {
        CAPTURE (i);
        f.run ("project.open", {{"path", pathOf (i)}});
        CHECK (f.track (a.track).at ("automation") == automation);
        a.checkCommandValue (commandValue);
    }
}

TEST_CASE ("T-211 AC2 a preset sets the command value of an automated parameter, with undo and redo",
           "[automation][presets][vst3]")
{
    constexpr double presetValue = 0.125; // "Quiet"
    const auto curve = GENERATE (Curve::singlePoint, Curve::constant, Curve::steps);
    const auto playing = GENERATE (false, true);
    const auto fromFile = GENERATE (false, true);
    CAPTURE (nameOf (curve), playing, fromFile);
    Fixture f;
    Automated a (f, "VibeTestSynth", curve);

    std::string preset = "program:1";
    if (fromFile)
    {
        struct Visitor final : juce::ExtensionsVisitor
        {
            juce::MemoryBlock data;
            void visitVST3Client (const VST3Client& client) override { data = client.getPreset(); }
        } visitor;
        a.removePoints();
        a.set (presetValue);
        auto& plugin = f.plugin (a.device);
        plugin.getAudioPluginInstance()->getExtensions (visitor);
        const auto file = f.presetRoot.path()
                              .getChildFile (plugin.desc.manufacturerName)
                              .getChildFile (plugin.desc.name)
                              .getChildFile ("Quiet.vstpreset");
        REQUIRE (file.getParentDirectory().createDirectory());
        REQUIRE (file.replaceWithData (visitor.data.getData(), visitor.data.getSize()));
        preset = "file:" + file.getFullPathName().toStdString();
        a.set (commandValue);
        a.setPoints();
    }
    const auto automation = f.track (a.track).at ("automation");
    if (playing)
    {
        f.run ("transport.play");
        REQUIRE (f.pluginGets (a.device, playedValue));
    }

    const int repeats = playing && curve == Curve::steps ? 20 : 2;
    for (int i = 0; i < repeats; ++i)
    {
        CAPTURE (i);
        pumpMessageLoop (i % 13);
        f.run ("device.loadPreset", {{"deviceId", a.device}, {"presetId", preset}});
        CHECK (is (a.reported(), presetValue));
        f.run ("edit.undo");
        CHECK (is (a.reported(), commandValue));
        f.run ("edit.redo");
        CHECK (is (a.reported(), presetValue));
        f.run ("edit.undo");
        CHECK (is (a.reported(), commandValue));
    }
    f.run ("edit.redo");
    if (playing)
        CHECK (f.pluginGets (a.device, playedValue)); // the automation goes on
    CHECK (f.track (a.track).at ("automation") == automation);
    f.run ("transport.stop");
    a.checkCommandValue (presetValue);
    f.run ("edit.undo"); // the points are back
    f.run ("edit.undo");
    a.checkCommandValue (commandValue);
}

TEST_CASE ("T-211 a drag in the plugin's window during playback sets the command value", "[automation][gestures][vst3]")
{
    const auto curve = GENERATE (Curve::singlePoint, Curve::constant, Curve::steps);
    CAPTURE (nameOf (curve));
    Fixture f;
    Automated a (f, "VibeTestGain", curve);
    auto& dragged = *vibe::model::hostedDeviceParameters (f.plugin (a.device)).at (0).parameter;
    std::vector<vibe::model::ParameterGesture> gestures;
    vibe::model::ParameterGestureWatcher watcher (f.plugin (a.device),
                                                  [&gestures] (const auto& gesture) { gestures.push_back (gesture); });
    const auto drag = [&dragged] (const std::vector<float>& values)
    {
        dragged.beginChangeGesture();
        for (const auto value : values)
        {
            dragged.setValueNotifyingHost (value);
            pumpMessageLoop (10);
        }
        pumpMessageLoop (300); // held: automation plays its values again
        dragged.endChangeGesture();
    };
    const auto automation = f.track (a.track).at ("automation");
    f.run ("transport.play");
    REQUIRE (f.pluginGets (a.device, playedValue));

    drag ({});
    drag ({0.5f, static_cast<float> (a.reported())}); // back to the command value
    CHECK (gestures.empty());

    drag ({0.7f, 0.6f});
    REQUIRE (gestures.size() == 1);
    CHECK (is (gestures[0].before, commandValue));
    CHECK (is (gestures[0].after, 0.6));
    CHECK (f.pluginGets (a.device, playedValue));
    f.run ("device.setParameter", vibe::commands::parameterGestureCommand (f.dispatcher.context(), gestures[0]));
    CHECK (is (a.reported(), 0.6));
    f.run ("edit.undo");
    CHECK (is (a.reported(), commandValue));
    f.run ("edit.redo");
    CHECK (is (a.reported(), 0.6));
    CHECK (f.pluginGets (a.device, playedValue));
    CHECK (f.track (a.track).at ("automation") == automation);
    f.run ("transport.stop");
    a.checkCommandValue (0.6);
}
