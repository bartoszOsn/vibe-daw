// T-044: plugin editor windows (device.openEditor / device.closeEditor, vibe/model/PluginEditors.h).
// AC1: a headless engine returns not_supported for device.openEditor.
// Also, with a test editor host that makes plain (off-screen) components instead of native windows: one window per
// device, reopening focuses it, built-in devices have none, the window closes with device.remove / undo of
// device.add* / track.delete / project.new, opening and closing record no undo step, and a parameter gesture in
// the editor becomes one undoable device.setParameter step. Real native windows are checked by the desktop app's
// --smoke-test=plugin-editor (AC2, Windows CI).

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/ParameterGestures.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/PluginEditors.h"
#include "vibe/rpc/JsonRpc.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <memory>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::AccessLevel;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

CommandResult callExpectingError (CommandDispatcher& dispatcher, std::string_view method, const json& params,
                                  ErrorCode expected)
{
    auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    return result;
}

/** What the test editor host has done. Shared with the host, which the engine owns. */
struct EditorLog
{
    int created = 0;
    int destroyed = 0;
    std::vector<std::string> titles;
    std::vector<vibe::model::ParameterGesture> gestures;
};

/** A stand-in for a native editor window: a component that is never put on the desktop, so no display is needed.
    Like the desktop app's window it watches the plugin's parameter gestures. */
class TestEditorWindow final : public juce::Component
{
public:
    TestEditorWindow (tracktion::Plugin& plugin, const vibe::model::PluginEditorHost& host,
                      std::shared_ptr<EditorLog> editorLog)
        : log (std::move (editorLog))
        , watcher (plugin, [&host] (const vibe::model::ParameterGesture& g) { host.reportParameterGesture (g); })
    {
        setName (vibe::model::editorWindowTitle (plugin));
        setSize (300, 200);
        ++log->created;
        log->titles.push_back (getName().toStdString());
    }

    ~TestEditorWindow() override { ++log->destroyed; }

private:
    std::shared_ptr<EditorLog> log;
    vibe::model::ParameterGestureWatcher watcher;
};

class TestEditorHost final : public vibe::model::PluginEditorHost
{
public:
    explicit TestEditorHost (std::shared_ptr<EditorLog> editorLog)
        : log (std::move (editorLog))
    {
    }

    std::unique_ptr<juce::Component> createPluginWindow (tracktion::PluginWindowState& state) override
    {
        auto* windowState = dynamic_cast<tracktion::Plugin::WindowState*> (&state);
        if (windowState == nullptr || vibe::model::editorUnavailableReason (windowState->plugin))
            return nullptr;
        return std::make_unique<TestEditorWindow> (windowState->plugin, *this, log);
    }

private:
    std::shared_ptr<EditorLog> log;
};

std::string catalogueId (CommandDispatcher& dispatcher, const std::string& name)
{
    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    for (const auto& plugin : plugins)
        if (plugin.at ("name") == name)
            return plugin.at ("id").get<std::string>();
    FAIL ("plugin " << name << " is not in plugins.list");
    return {};
}

/** A project with audio track "Keys" holding VibeTestGain; with `withEditorHost`, the engine has a TestEditorHost
    whose gesture handler records gestures and runs them as commands (as the desktop app does through its RPC
    server). */
struct Fixture
{
    std::shared_ptr<EditorLog> log = std::make_shared<EditorLog>();
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string trackId;
    std::string gainId;
    std::string testGain;

    explicit Fixture (bool withEditorHost)
        : testEngine (vibe::AudioDeviceMode::none, withEditorHost ? editorHostFactory (log) : nullptr)
    {
        const juce::File engineExe (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        REQUIRE (engineExe.existsAsFile());
        dispatcher.context().pluginScanner().workerExecutable = engineExe;
        const auto scanned = call (dispatcher, "plugins.scan",
                                   {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
        INFO (scanned.dump());
        REQUIRE (scanned.at ("failed") == json::array());
        testGain = catalogueId (dispatcher, "VibeTestGain");

        call (dispatcher, "project.new");
        trackId = call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Keys"}})
                      .at ("track")
                      .at ("id")
                      .get<std::string>();
        gainId = addEffect (trackId, testGain);

        if (auto* host = vibe::model::pluginEditorHost (testEngine.engine()))
            host->setParameterGestureHandler (
                [this] (const vibe::model::ParameterGesture& gesture)
                {
                    log->gestures.push_back (gesture);
                    const auto result =
                        dispatcher.dispatch (vibe::commands::parameterGestureMethod,
                                             vibe::commands::parameterGestureCommand (dispatcher.context(), gesture));
                    INFO (result.toJson().dump());
                    CHECK (result.ok());
                });
    }

    ~Fixture()
    {
        if (auto* host = vibe::model::pluginEditorHost (testEngine.engine()))
            host->setParameterGestureHandler ({});
    }

    static std::function<std::unique_ptr<vibe::model::PluginEditorHost>()>
    editorHostFactory (std::shared_ptr<EditorLog> editorLog)
    {
        return [editorLog] { return std::make_unique<TestEditorHost> (editorLog); };
    }

    std::string addEffect (const std::string& track, const std::string& pluginId)
    {
        auto id = call (dispatcher, "device.addEffect", {{"trackId", track}, {"pluginId", pluginId}})
                      .at ("device")
                      .at ("id")
                      .get<std::string>();
        pumpMessageLoop();
        return id;
    }

    tracktion::Plugin* plugin (const std::string& deviceId)
    {
        const auto location = vibe::model::findDevice (dispatcher.context().project()->edit(), deviceId);
        return location ? location->plugin : nullptr;
    }

    bool isOpen (const std::string& deviceId)
    {
        auto* p = plugin (deviceId);
        return p != nullptr && vibe::model::isEditorOpen (*p);
    }

    json history() { return call (dispatcher, "edit.getHistory"); }
};

json openEditor (CommandDispatcher& d, const std::string& deviceId)
{
    return call (d, "device.openEditor", {{"deviceId", deviceId}});
}

json closeEditor (CommandDispatcher& d, const std::string& deviceId)
{
    return call (d, "device.closeEditor", {{"deviceId", deviceId}});
}
} // namespace

TEST_CASE ("T-044 AC1 headless engine returns not_supported for device.openEditor", "[plugin-editor]")
{
    Fixture f (false);
    auto& d = f.dispatcher;
    REQUIRE (vibe::model::pluginEditorHost (f.testEngine.engine()) == nullptr);

    auto result = callExpectingError (d, "device.openEditor", {{"deviceId", f.gainId}}, ErrorCode::notSupported);
    CHECK (result.toJson().at ("error").at ("code") == "not_supported");
    CHECK (result.error().data.at ("reason") == "headless");
    CHECK (result.error().message.find ("desktop app") != std::string::npos);
    CHECK_FALSE (f.isOpen (f.gainId));

    // Whatever the device: no window can ever be shown.
    callExpectingError (d, "device.openEditor", {{"deviceId", "nope"}}, ErrorCode::notSupported);
    callExpectingError (d, "device.closeEditor", {{"deviceId", f.gainId}}, ErrorCode::notSupported);

    // Over JSON-RPC: -32014 with data.code, also on a read-only connection (mutates: false).
    const auto outcome = vibe::rpc::handleJsonRpcMessage (
        json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "device.openEditor"}, {"params", {{"deviceId", f.gainId}}}}
            .dump(),
        d, AccessLevel::read);
    REQUIRE (outcome.response.has_value());
    const auto response = json::parse (*outcome.response);
    CHECK (response.at ("error").at ("code") == -32014);
    CHECK (response.at ("error").at ("data").at ("code") == "not_supported");
    CHECK_FALSE (outcome.projectChanged);
}

TEST_CASE ("T-044 commands are not mutating and need a project", "[plugin-editor]")
{
    vibe::test::TestEngine engine;
    CommandDispatcher d (engine.engine());
    CHECK_FALSE (d.isMutating ("device.openEditor"));
    CHECK_FALSE (d.isMutating ("device.closeEditor"));
    callExpectingError (d, "device.openEditor", {{"deviceId", "1"}}, ErrorCode::noProject);
}

TEST_CASE ("T-044 one editor window per device; reopening focuses it; closing", "[plugin-editor]")
{
    Fixture f (true);
    auto& d = f.dispatcher;
    const auto dirtyBefore = call (d, "project.get").at ("dirty");

    CHECK (openEditor (d, f.gainId) == json ({{"deviceId", f.gainId}, {"alreadyOpen", false}}));
    CHECK (f.isOpen (f.gainId));
    CHECK (f.log->created == 1);
    CHECK (f.log->titles == std::vector<std::string>{"Keys - VibeTestGain"});
    auto* window = f.plugin (f.gainId)->windowState->pluginWindow.get();

    // Reopening brings the same window to the front.
    CHECK (openEditor (d, f.gainId) == json ({{"deviceId", f.gainId}, {"alreadyOpen", true}}));
    CHECK (f.log->created == 1);
    CHECK (f.plugin (f.gainId)->windowState->pluginWindow.get() == window);

    // A second device gets its own window.
    const auto second = f.addEffect (f.trackId, f.testGain);
    CHECK (openEditor (d, second).at ("alreadyOpen") == false);
    CHECK (f.log->created == 2);
    CHECK (f.isOpen (f.gainId));

    CHECK (closeEditor (d, f.gainId) == json ({{"deviceId", f.gainId}, {"wasOpen", true}}));
    CHECK_FALSE (f.isOpen (f.gainId));
    CHECK (f.isOpen (second));
    CHECK (closeEditor (d, f.gainId) == json ({{"deviceId", f.gainId}, {"wasOpen", false}}));
    CHECK (f.log->destroyed == 1);

    // Opening and closing windows records no undo step and does not mark the project changed.
    pumpMessageLoop (200);
    const auto history = f.history();
    CHECK (history.at ("undoDescription") == "device.addEffect");
    CHECK (history.at ("canRedo") == false);
    CHECK (call (d, "edit.undo").at ("description") == "device.addEffect"); // the second device; closes its window
    CHECK (f.log->destroyed == 2);
    CHECK (call (d, "project.get").at ("dirty") == dirtyBefore);

    callExpectingError (d, "device.openEditor", {{"deviceId", "nope"}}, ErrorCode::deviceNotFound);
    callExpectingError (d, "device.closeEditor", {{"deviceId", "nope"}}, ErrorCode::deviceNotFound);
}

TEST_CASE ("T-044 built-in devices have no editor window", "[plugin-editor]")
{
    Fixture f (true);
    auto& d = f.dispatcher;
    const auto eq = f.addEffect (f.trackId, "eq");
    const auto result = callExpectingError (d, "device.openEditor", {{"deviceId", eq}}, ErrorCode::notSupported);
    CHECK (result.error().data.at ("reason") == "no_editor");
    CHECK (result.error().message.find ("device.setParameter") != std::string::npos);
    CHECK (closeEditor (d, eq).at ("wasOpen") == false);
    CHECK (f.log->created == 0);
}

TEST_CASE ("T-044 editor windows close with their device, track and project", "[plugin-editor]")
{
    Fixture f (true);
    auto& d = f.dispatcher;

    SECTION ("device.remove, and undoing it does not reopen the window")
    {
        openEditor (d, f.gainId);
        call (d, "device.remove", {{"deviceId", f.gainId}});
        CHECK (f.log->destroyed == 1);
        call (d, "edit.undo");
        pumpMessageLoop (200);
        REQUIRE (f.plugin (f.gainId) != nullptr);
        CHECK_FALSE (f.isOpen (f.gainId));
        CHECK (f.log->created == 1);
        CHECK (openEditor (d, f.gainId).at ("alreadyOpen") == false); // the restored device opens again
    }

    SECTION ("undoing device.addEffect")
    {
        openEditor (d, f.gainId);
        call (d, "edit.undo");
        CHECK (f.plugin (f.gainId) == nullptr);
        CHECK (f.log->destroyed == 1);
    }

    SECTION ("track.delete")
    {
        openEditor (d, f.gainId);
        call (d, "track.delete", {{"trackId", f.trackId}});
        CHECK (f.log->destroyed == 1);
    }

    SECTION ("track.delete of a group closes the windows of its tracks and its own (T-123)")
    {
        const auto inner = call (d, "track.group", {{"trackIds", {f.trackId}}}).at ("group").at ("id");
        const auto outer = call (d, "track.group", {{"trackIds", {inner}}}).at ("group").at ("id");
        openEditor (d, f.gainId);
        openEditor (d, f.addEffect (inner.get<std::string>(), f.testGain));
        openEditor (d, f.addEffect (outer.get<std::string>(), f.testGain));
        REQUIRE (f.log->created == 3);
        call (d, "track.delete", {{"trackId", outer}});
        CHECK (f.log->destroyed == 3);
    }

    SECTION ("project.new")
    {
        openEditor (d, f.gainId);
        call (d, "project.new");
        CHECK (f.log->destroyed == 1);
    }

    SECTION ("master device: title says Master; project.new closes it")
    {
        const auto master = f.addEffect ("master", f.testGain);
        openEditor (d, master);
        CHECK (f.log->titles.back() == "Master - VibeTestGain");
        call (d, "project.new");
        CHECK (f.log->destroyed == 1);
    }
}

TEST_CASE ("T-138 the editor window of a layer's instrument closes with its layer, rack and track",
           "[plugin-editor][rack]")
{
    Fixture f (true);
    auto& d = f.dispatcher;
    const auto track = call (d, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    const auto device =
        call (d, "device.addInstrument", {{"trackId", track}, {"pluginId", catalogueId (d, "VibeTestSynth")}})
            .at ("device")
            .at ("id")
            .get<std::string>();
    const auto rack = call (d, "rack.create", {{"trackId", track}});
    pumpMessageLoop();
    openEditor (d, device);
    REQUIRE (f.isOpen (device));

    SECTION ("layer.remove")
    {
        call (d, "layer.remove", {{"layerId", rack.at ("layerId")}});
    }
    SECTION ("device.remove of the rack")
    {
        call (d, "device.remove", {{"deviceId", rack.at ("deviceId")}});
    }
    SECTION ("another instrument on the track")
    {
        call (d, "device.addInstrument", {{"trackId", track}, {"pluginId", "synth"}});
    }
    SECTION ("track.delete")
    {
        call (d, "track.delete", {{"trackId", track}});
    }
    pumpMessageLoop();
    CHECK (f.log->destroyed == f.log->created);
    call (d, "edit.undo");
    CHECK (f.plugin (device) != nullptr);
    CHECK_FALSE (f.isOpen (device));
}

TEST_CASE ("T-044 a parameter gesture in the editor is one undoable device.setParameter step", "[plugin-editor]")
{
    Fixture f (true);
    auto& d = f.dispatcher;
    openEditor (d, f.gainId);
    pumpMessageLoop (200);
    CHECK (call (d, "project.get").at ("dirty") == true); // the new device

    const auto parameters = vibe::model::hostedDeviceParameters (*f.plugin (f.gainId));
    REQUIRE (parameters.size() == 1); // gainDb
    auto& gain = *parameters.front().parameter;
    const auto& parameterId = parameters.front().id;
    const auto start = gain.getValue();
    REQUIRE_THAT (start, Catch::Matchers::WithinAbs (60.0 / 72.0, 1.0e-4)); // 0 dB in -60..+12 dB

    const auto parameterValue = [&]
    {
        return call (d, "device.getParameter", {{"deviceId", f.gainId}, {"parameterId", parameterId}})
            .at ("parameter")
            .at ("normalized")
            .get<double>();
    };

    // What the host sees when the user drags the gain control: begin, several values, end.
    gain.beginChangeGesture();
    gain.setValueNotifyingHost (0.7f);
    gain.setValueNotifyingHost (0.6f);
    gain.setValueNotifyingHost (0.5f);
    gain.endChangeGesture();

    REQUIRE (f.log->gestures.size() == 1);
    CHECK (f.log->gestures[0].deviceId == f.gainId);
    CHECK (f.log->gestures[0].parameterId == parameterId);
    CHECK_THAT (f.log->gestures[0].before, Catch::Matchers::WithinAbs (start, 1.0e-6));
    CHECK_THAT (f.log->gestures[0].after, Catch::Matchers::WithinAbs (0.5, 1.0e-6));
    CHECK (f.history().at ("undoDescription") == "device.setParameter");
    CHECK_THAT (parameterValue(), Catch::Matchers::WithinAbs (0.5, 1.0e-4));

    // One step: undo goes back to the value before the gesture, redo to its end.
    CHECK (call (d, "edit.undo").at ("description") == "device.setParameter");
    CHECK_THAT (parameterValue(), Catch::Matchers::WithinAbs (start, 1.0e-4));
    CHECK (f.history().at ("undoDescription") == "device.addEffect");
    call (d, "edit.redo");
    CHECK_THAT (parameterValue(), Catch::Matchers::WithinAbs (0.5, 1.0e-4));

    SECTION ("a gesture that ends where it started, or a change without a gesture, records nothing")
    {
        const auto before = f.history();
        gain.beginChangeGesture();
        gain.setValueNotifyingHost (0.9f);
        gain.setValueNotifyingHost (0.5f);
        gain.endChangeGesture();
        gain.setValueNotifyingHost (0.3f); // no gesture: the plugin changed it by itself
        CHECK (f.log->gestures.size() == 1);
        CHECK (f.history() == before);
    }

    SECTION ("after the window is closed, gestures are no longer watched")
    {
        closeEditor (d, f.gainId);
        gain.beginChangeGesture();
        gain.setValueNotifyingHost (0.2f);
        gain.endChangeGesture();
        CHECK (f.log->gestures.size() == 1);
    }

    SECTION ("the value set in the editor is saved with the project")
    {
        vibe::test::TempDir dir;
        const auto path = dir.file ("Gesture.vibe").getFullPathName().toStdString();
        call (d, "project.save", {{"path", path}});
        call (d, "project.open", {{"path", path}});
        pumpMessageLoop (200);
        CHECK_THAT (parameterValue(), Catch::Matchers::WithinAbs (0.5, 1.0e-4));
    }
}

TEST_CASE ("T-044 gesture start is used once by device.setParameter", "[plugin-editor]")
{
    Fixture f (true);
    auto& context = f.dispatcher.context();
    context.noteParameterGestureStart ("1", "2", 0.25f);
    context.noteParameterGestureStart ("1", "2", 0.75f); // an earlier start is kept
    CHECK (context.takeParameterGestureStart ("1", "2") == 0.25f);
    CHECK_FALSE (context.takeParameterGestureStart ("1", "2").has_value());

    context.noteParameterGestureStart ("1", "2", 0.25f);
    call (f.dispatcher, "project.new"); // a new project forgets the old one's gestures
    CHECK_FALSE (context.takeParameterGestureStart ("1", "2").has_value());
}
