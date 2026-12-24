// T-042: plugin state persistence and presets (device.listPresets, device.loadPreset).
// AC1: parameters set on VibeTestGain and the built-in synth survive save -> open: device.listParameters is
//      identical and the render matches (same golden before save and after open).
// AC2: device.listPresets on VibeTestSynth lists its two factory programs; loading the second changes the render.
//      Also .vstpreset files from the VST3 preset folders (a test folder replaces the standard ones).
// AC3: device.loadPreset is undoable (one step; undo restores the state from before the load, redo re-applies it).

#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/DevicePresets.h"
#include "vibe/model/Devices.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>

using nlohmann::json;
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

std::string catalogueId (CommandDispatcher& dispatcher, const std::string& name)
{
    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    for (const auto& plugin : plugins)
        if (plugin.at ("name") == name)
            return plugin.at ("id").get<std::string>();
    FAIL ("plugin " << name << " is not in plugins.list");
    return {};
}

/** Project with a MIDI track "Keys"; the test VST3 plugins scanned; a temporary folder as the only VST3 preset
    root (hermetic: the machine's real preset folders are never searched). */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir presetRoot;
    std::string midi;
    std::string testSynth;
    std::string testGain;

    explicit Fixture (vibe::AudioDeviceMode audioDevice = vibe::AudioDeviceMode::none)
        : testEngine (audioDevice)
    {
        const juce::File engineExe (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        REQUIRE (engineExe.existsAsFile());
        dispatcher.context().pluginScanner().workerExecutable = engineExe;
        dispatcher.context().vst3PresetRoots() = {presetRoot.path()};
        const auto scanned = call (dispatcher, "plugins.scan",
                                   {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
        REQUIRE (scanned.at ("failed") == json::array());
        testSynth = catalogueId (dispatcher, "VibeTestSynth");
        testGain = catalogueId (dispatcher, "VibeTestGain");

        call (dispatcher, "project.new");
        midi = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Keys"}})
                   .at ("track")
                   .at ("id")
                   .get<std::string>();
        pumpMessageLoop();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    std::string addInstrument (const std::string& pluginId)
    {
        auto id = call (dispatcher, "device.addInstrument", {{"trackId", midi}, {"pluginId", pluginId}})
                      .at ("device")
                      .at ("id")
                      .get<std::string>();
        pumpMessageLoop();
        return id;
    }

    std::string addEffect (const std::string& pluginId)
    {
        auto id = call (dispatcher, "device.addEffect", {{"trackId", midi}, {"pluginId", pluginId}})
                      .at ("device")
                      .at ("id")
                      .get<std::string>();
        pumpMessageLoop();
        return id;
    }

    json parameters (const std::string& deviceId)
    {
        return call (dispatcher, "device.listParameters", {{"deviceId", deviceId}}).at ("parameters");
    }

    json parameterNamed (const std::string& deviceId, const std::string& name)
    {
        const auto all = parameters (deviceId);
        for (const auto& parameter : all)
            if (parameter.at ("name") == name)
                return parameter;
        FAIL ("device " << deviceId << " has no parameter " << name);
        return {};
    }

    double gainOf (const std::string& deviceId)
    {
        return parameterNamed (deviceId, "Gain").at ("normalized").get<double>();
    }

    void set (const std::string& deviceId, const std::string& parameterId, const std::string& field, double value)
    {
        call (dispatcher, "device.setParameter",
              {{"deviceId", deviceId}, {"parameterId", parameterId}, {field, value}});
        pumpMessageLoop();
    }

    json presets (const std::string& deviceId)
    {
        const auto result = call (dispatcher, "device.listPresets", {{"deviceId", deviceId}});
        CHECK (result.at ("deviceId") == deviceId);
        return result.at ("presets");
    }

    json loadPreset (const std::string& deviceId, const std::string& presetId)
    {
        auto result = call (dispatcher, "device.loadPreset", {{"deviceId", deviceId}, {"presetId", presetId}});
        pumpMessageLoop();
        CHECK (result.at ("deviceId") == deviceId);
        return result.at ("preset");
    }

    /** The hosted plugin of a VST3 device. */
    juce::AudioPluginInstance& instance (const std::string& deviceId)
    {
        const auto location = vibe::model::findDevice (edit(), deviceId);
        REQUIRE (location.has_value());
        auto* external = dynamic_cast<tracktion::ExternalPlugin*> (location->plugin);
        REQUIRE (external != nullptr);
        REQUIRE (external->getAudioPluginInstance() != nullptr);
        return *external->getAudioPluginInstance();
    }

    /** The device's current state as .vstpreset data (as a "save preset" in a host would write it). */
    juce::MemoryBlock vstPreset (const std::string& deviceId)
    {
        struct Visitor final : juce::ExtensionsVisitor
        {
            juce::MemoryBlock data;
            void visitVST3Client (const VST3Client& client) override { data = client.getPreset(); }
        } visitor;
        instance (deviceId).getExtensions (visitor);
        REQUIRE (visitor.data.getSize() > 48);
        return visitor.data;
    }

    void undo (const std::string& description)
    {
        CHECK (call (dispatcher, "edit.undo") == json ({{"applied", true}, {"description", description}}));
        pumpMessageLoop();
    }

    void redo()
    {
        CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
        pumpMessageLoop();
    }
};

void addC4Clip (Fixture& f)
{
    const auto clip = call (f.dispatcher, "clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 1}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    call (f.dispatcher, "notes.add",
          {{"clipId", clip}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 1}, {"velocity", 127}}}}});
    pumpMessageLoop();
}

constexpr double renderRate = 48000.0;
constexpr double renderSeconds = 0.6;

/** 16-bit master render of 0.6 s (C4 for 0.5 s plus the tail), both channels. */
juce::AudioBuffer<float> renderMaster (Fixture& f, const juce::File& file)
{
    vibe::RenderOptions options;
    options.sampleRate = renderRate;
    options.blockSize = 512;
    options.bitDepth = 16;
    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (renderSeconds));
    const auto render = vibe::renderToWav (f.edit(), range, file, options);
    INFO (render.error);
    REQUIRE (render.ok);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    REQUIRE (reader->numChannels == 2);
    juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

float peakOf (const juce::AudioBuffer<float>& buffer)
{
    float peak = 0.0f;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        peak = std::max (peak, buffer.getMagnitude (ch, 0, buffer.getNumSamples()));
    return peak;
}

/** Left and right must be identical (centred mono source); the golden stores one channel (ADR-016). */
juce::File monoGoldenCandidate (const juce::AudioBuffer<float>& stereo, const juce::File& file)
{
    for (int i = 0; i < stereo.getNumSamples(); ++i)
    {
        if (!juce::exactlyEqual (stereo.getSample (0, i), stereo.getSample (1, i)))
        {
            INFO ("left and right differ at sample " << i);
            REQUIRE (false);
        }
    }
    juce::AudioBuffer<float> mono (1, stereo.getNumSamples());
    mono.copyFrom (0, 0, stereo, 0, 0, stereo.getNumSamples());
    REQUIRE (vibe::test::writeWav (file, mono, renderRate, 16));
    return file;
}

void checkGolden (const juce::File& rendered, const juce::String& goldenName)
{
    const auto result = vibe::test::compareWithGolden (rendered, goldenName);
    if (result.updated)
        WARN (result.message);
    INFO (result.message);
    CHECK (result.passed);
}

void save (Fixture& f, const std::string& path)
{
    const auto history = call (f.dispatcher, "edit.getHistory");
    call (f.dispatcher, "project.save", {{"path", path}});
    pumpMessageLoop();
    CHECK (call (f.dispatcher, "edit.getHistory") == history);
    CHECK (call (f.dispatcher, "project.get").at ("dirty") == false);
}

void open (Fixture& f, const std::string& path)
{
    call (f.dispatcher, "project.open", {{"path", path}});
    pumpMessageLoop (200);
    CHECK (call (f.dispatcher, "project.get").at ("dirty") == false);
}

void writePresetFile (const juce::File& file, const juce::MemoryBlock& data)
{
    REQUIRE (file.getParentDirectory().createDirectory());
    REQUIRE (file.replaceWithData (data.getData(), data.getSize()));
}

const char* const persistenceGolden = "persist-synth-level-minus6db-testgain-minus6db-c4-1beat-mono-16bit.wav";
} // namespace

TEST_CASE ("T-042 AC1 parameters of VibeTestGain and the built-in synth survive save and open; the render matches",
           "[golden][commands][devices][presets][vst3][project]")
{
    Fixture f;
    const auto synth = f.addInstrument ("synth");
    const auto gain = f.addEffect (f.testGain);
    addC4Clip (f);
    const auto gainId = f.parameterNamed (gain, "Gain").at ("id").get<std::string>();

    const auto unity = peakOf (renderMaster (f, f.testEngine.tempDir().file ("unity-stereo.wav")));
    f.set (synth, "level", "value", -6.0);
    f.set (gain, gainId, "value", -6.0);
    const auto synthParameters = f.parameters (synth);
    const auto gainParameters = f.parameters (gain);
    CHECK (f.parameterNamed (gain, "Gain").at ("value") == -6.0);
    CHECK (f.parameterNamed (synth, "Level").at ("value") == -6.0);

    // Built-in synth at -6 dB through VibeTestGain at -6 dB: the synth's C4 at a quarter of its unity level.
    const auto before = renderMaster (f, f.testEngine.tempDir().file ("before-stereo.wav"));
    REQUIRE (peakOf (before) > 0.01f);
    CHECK (std::abs (20.0 * std::log10 (peakOf (before) / unity) + 12.0) < 0.1); // -6 dB twice
    checkGolden (monoGoldenCandidate (before, f.testEngine.tempDir().file ("before-mono.wav")), persistenceGolden);

    vibe::test::TempDir dir;
    const auto path = dir.file ("presets.vibe").getFullPathName().toStdString();
    save (f, path);

    open (f, path);
    CHECK (f.parameters (synth) == synthParameters);
    CHECK (f.parameters (gain) == gainParameters);
    const auto after = renderMaster (f, f.testEngine.tempDir().file ("after-stereo.wav"));
    checkGolden (monoGoldenCandidate (after, f.testEngine.tempDir().file ("after-mono.wav")), persistenceGolden);
}

TEST_CASE ("T-042 AC1 a loaded preset survives save and open", "[commands][devices][presets][vst3][project]")
{
    Fixture f;
    const auto synth = f.addInstrument (f.testSynth);
    f.loadPreset (synth, "program:1");
    const auto parameters = f.parameters (synth);
    CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);

    vibe::test::TempDir dir;
    const auto path = dir.file ("program.vibe").getFullPathName().toStdString();
    save (f, path);
    open (f, path);
    CHECK (f.parameters (synth) == parameters);
    CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
    CHECK (f.instance (synth).getCurrentProgram() == 1);
}

TEST_CASE ("T-042 AC2 listPresets on VibeTestSynth lists its two programs; loading the second changes the render",
           "[commands][devices][presets][vst3]")
{
    Fixture f;
    const auto synth = f.addInstrument (f.testSynth);
    addC4Clip (f);

    const auto presets = f.presets (synth);
    CHECK (presets == json::parse (R"([
        {"id": "program:0", "name": "Default", "kind": "program"},
        {"id": "program:1", "name": "Quiet", "kind": "program"}])"));

    const auto defaultPeak = peakOf (renderMaster (f, f.testEngine.tempDir().file ("default.wav")));
    CHECK (std::abs (defaultPeak - 0.5f) < 0.001f);

    CHECK (f.loadPreset (synth, "program:1") == presets.at (1));
    CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
    const auto quietPeak = peakOf (renderMaster (f, f.testEngine.tempDir().file ("quiet.wav")));
    CHECK (std::abs (quietPeak - 0.125f) < 0.001f);

    // Loading the current program again resets parameters changed since.
    f.set (synth, f.parameterNamed (synth, "Gain").at ("id").get<std::string>(), "normalized", 0.9);
    f.loadPreset (synth, "program:1");
    CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);

    f.loadPreset (synth, "program:0");
    CHECK (std::abs (peakOf (renderMaster (f, f.testEngine.tempDir().file ("back.wav"))) - 0.5f) < 0.001f);
}

TEST_CASE ("T-042 AC2 listPresets finds .vstpreset files of the plugin in its VST3 preset folder",
           "[commands][devices][presets][vst3]")
{
    Fixture f;
    const auto synth = f.addInstrument (f.testSynth);
    const auto gain = f.addEffect (f.testGain);
    addC4Clip (f);
    const auto gainId = f.parameterNamed (synth, "Gain").at ("id").get<std::string>();

    // A user preset of VibeTestSynth with gain 0.25, saved as a host would, in <root>/<vendor>/<plugin>/<subfolder>.
    f.set (synth, gainId, "normalized", 0.25);
    const auto synthFolder = f.presetRoot.path().getChildFile ("Vibe DAW").getChildFile ("VibeTestSynth");
    const auto mine = synthFolder.getChildFile ("Leads").getChildFile ("Mine.vstpreset");
    writePresetFile (mine, f.vstPreset (synth));
    // Not presets of VibeTestSynth: VibeTestGain's preset in VibeTestSynth's folder, a file that is no .vstpreset,
    // another extension, and VibeTestGain's own folder.
    writePresetFile (synthFolder.getChildFile ("Foreign.vstpreset"), f.vstPreset (gain));
    writePresetFile (synthFolder.getChildFile ("Broken.vstpreset"), juce::MemoryBlock ("not a preset", 12));
    writePresetFile (synthFolder.getChildFile ("Notes.txt"), f.vstPreset (synth));
    const auto gainPreset = f.presetRoot.path().getChildFile ("Vibe DAW/VibeTestGain/Loud.vstpreset");
    writePresetFile (gainPreset, f.vstPreset (gain));

    f.set (synth, gainId, "normalized", 0.5);
    const auto presets = f.presets (synth);
    REQUIRE (presets.size() == 3);
    CHECK (presets.at (0).at ("name") == "Default");
    CHECK (presets.at (1).at ("name") == "Quiet");
    const auto path = mine.getFullPathName().toStdString();
    CHECK (presets.at (2) == json ({{"id", "file:" + path}, {"name", "Mine"}, {"kind", "file"}, {"path", path}}));

    const auto gainPresets = f.presets (gain);
    // VibeTestGain has a single program, which JUCE's VST3 wrapper does not publish as a program list.
    REQUIRE (gainPresets.size() == 1);
    CHECK (gainPresets.at (0).at ("name") == "Loud");
    CHECK (gainPresets.at (0).at ("kind") == "file");

    // Loading the file sets the saved state.
    CHECK (f.loadPreset (synth, "file:" + path) == presets.at (2));
    CHECK (std::abs (f.gainOf (synth) - 0.25) < 1e-6);
    CHECK (std::abs (peakOf (renderMaster (f, f.testEngine.tempDir().file ("file.wav"))) - 0.25f) < 0.001f);

    SECTION ("a file deleted after listing returns not_found")
    {
        REQUIRE (mine.deleteFile());
        const auto r = callExpectingError (f.dispatcher, "device.loadPreset",
                                           {{"deviceId", synth}, {"presetId", "file:" + path}}, ErrorCode::notFound);
        CHECK (r.error().data.at ("path") == path);

        // Also a missing file that was never listed, as long as it lies in the plugin's preset folders.
        const auto missing = synthFolder.getChildFile ("Leads/Gone.vstpreset").getFullPathName().toStdString();
        callExpectingError (f.dispatcher, "device.loadPreset", {{"deviceId", synth}, {"presetId", "file:" + missing}},
                            ErrorCode::notFound);
    }

    SECTION ("a missing file outside the plugin's preset folders returns invalid_params, not not_found")
    {
        vibe::test::TempDir elsewhere;
        const auto gainFolderMissing =
            f.presetRoot.path().getChildFile ("Vibe DAW/VibeTestGain/Gone.vstpreset").getFullPathName();
        const auto escaping = synthFolder.getFullPathName() + "/../../../Gone.vstpreset";
        for (const auto& missing : {elsewhere.file ("Gone.vstpreset").getFullPathName(),
                                    f.presetRoot.path().getChildFile ("Gone.vstpreset").getFullPathName(),
                                    gainFolderMissing, escaping, juce::String ("relative/Gone.vstpreset")})
        {
            const auto r = callExpectingError (f.dispatcher, "device.loadPreset",
                                               {{"deviceId", synth}, {"presetId", "file:" + missing.toStdString()}},
                                               ErrorCode::invalidParams);
            CHECK (r.error().data.at ("path") == "params.presetId");
        }
        // The device's preset folder is checked, not the root: the built-in synth has none.
        const auto builtIn = f.addInstrument ("synth");
        callExpectingError (f.dispatcher, "device.loadPreset",
                            {{"deviceId", builtIn}, {"presetId", "file:" + mine.getFullPathName().toStdString() + "x"}},
                            ErrorCode::invalidParams);
    }

    SECTION ("a preset file made for another plugin, or outside the preset folders, returns invalid_params")
    {
        for (const auto& file : {synthFolder.getChildFile ("Foreign.vstpreset"), gainPreset,
                                 synthFolder.getChildFile ("Broken.vstpreset")})
        {
            const auto r =
                callExpectingError (f.dispatcher, "device.loadPreset",
                                    {{"deviceId", synth}, {"presetId", "file:" + file.getFullPathName().toStdString()}},
                                    ErrorCode::invalidParams);
            CHECK (r.error().data.at ("path") == "params.presetId");
        }
        vibe::test::TempDir elsewhere;
        const auto outside = elsewhere.file ("Mine.vstpreset");
        REQUIRE (mine.copyFileTo (outside));
        callExpectingError (f.dispatcher, "device.loadPreset",
                            {{"deviceId", synth}, {"presetId", "file:" + outside.getFullPathName().toStdString()}},
                            ErrorCode::invalidParams);
        CHECK (std::abs (f.gainOf (synth) - 0.25) < 1e-6);
    }
}

#if !JUCE_WINDOWS
TEST_CASE ("T-042 AC2 symlink loops in a preset folder neither hang nor duplicate presets",
           "[commands][devices][presets][vst3]")
{
    Fixture f;
    const auto synth = f.addInstrument (f.testSynth);
    const auto gainId = f.parameterNamed (synth, "Gain").at ("id").get<std::string>();
    f.set (synth, gainId, "normalized", 0.25);
    const auto vendorFolder = f.presetRoot.path().getChildFile ("Vibe DAW");
    const auto synthFolder = vendorFolder.getChildFile ("VibeTestSynth");
    const auto mine = synthFolder.getChildFile ("Leads").getChildFile ("Mine.vstpreset");
    writePresetFile (mine, f.vstPreset (synth));

    // Two self-links (exponential with JUCE's default FollowSymlinks::yes), a link to the parent of the plugin's
    // folder (which contains the folder again), and a second name for the "Leads" folder.
    namespace fs = std::filesystem;
    const fs::path folder (synthFolder.getFullPathName().toStdString());
    fs::create_directory_symlink (".", folder / "loopA");
    fs::create_directory_symlink (".", folder / "loopB");
    fs::create_directory_symlink ("..", folder / "up");
    fs::create_directory_symlink ("Leads", folder / "Linked");
    // And a root listed twice.
    f.dispatcher.context().vst3PresetRoots().push_back (f.presetRoot.path());

    const auto presets = f.presets (synth);
    REQUIRE (presets.size() == 3);
    const auto path = mine.getFullPathName().toStdString();
    CHECK (presets.at (2) == json ({{"id", "file:" + path}, {"name", "Mine"}, {"kind", "file"}, {"path", path}}));

    // Loading through the listing still works, as does a program.
    f.set (synth, gainId, "normalized", 0.75);
    f.loadPreset (synth, "file:" + path);
    CHECK (std::abs (f.gainOf (synth) - 0.25) < 1e-6);
    f.loadPreset (synth, "program:1");
    CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
    // A second path to the same file is not a listed id.
    callExpectingError (f.dispatcher, "device.loadPreset",
                        {{"deviceId", synth}, {"presetId", "file:" + (folder / "Linked" / "Mine.vstpreset").string()}},
                        ErrorCode::invalidParams);
}
#endif

TEST_CASE ("T-042 AC2 program presets are resolved from the plugin alone", "[commands][devices][presets][vst3]")
{
    Fixture f;
    const auto synth = f.addInstrument (f.testSynth);
    const auto location = vibe::model::findDevice (f.edit(), synth);
    REQUIRE (location.has_value());
    const auto programs = vibe::model::deviceProgramPresets (*location->plugin);
    REQUIRE (programs.size() == 2);
    CHECK (json (programs) == f.presets (synth));
    // device.loadPreset with a program id needs no preset folder (DeviceCommands resolves it with
    // deviceProgramPresets).
    f.dispatcher.context().vst3PresetRoots() = {};
    f.loadPreset (synth, "program:1");
    CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
    CHECK (vibe::model::devicePresetFiles (*location->plugin, {f.presetRoot.path()}).empty());
}

TEST_CASE ("T-042 AC2 built-in devices without factory presets have none; unknown ids fail",
           "[commands][devices][presets]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto sampler = f.addInstrument ("sampler"); // the synth has some since T-128 (SynthTests.cpp)
    CHECK (f.presets (sampler) == json::array());

    const auto history = call (d, "edit.getHistory");
    auto r = callExpectingError (d, "device.loadPreset", {{"deviceId", sampler}, {"presetId", "program:0"}},
                                 ErrorCode::invalidParams);
    CHECK (r.error().data.at ("path") == "params.presetId");
    callExpectingError (d, "device.listPresets", {{"deviceId", "nope"}}, ErrorCode::deviceNotFound);
    callExpectingError (d, "device.loadPreset", {{"deviceId", "nope"}, {"presetId", "program:0"}},
                        ErrorCode::deviceNotFound);
    CHECK (call (d, "edit.getHistory") == history);
}

TEST_CASE ("T-042 AC2 an unknown program id of a VST3 device lists the device's presets",
           "[commands][devices][presets][vst3]")
{
    Fixture f;
    const auto synth = f.addInstrument (f.testSynth);
    for (const auto* id : {"program:2", "program:-1", "Quiet", "file:"})
    {
        const auto r = callExpectingError (f.dispatcher, "device.loadPreset", {{"deviceId", synth}, {"presetId", id}},
                                           ErrorCode::invalidParams);
        CHECK (r.error().message.find ("\"program:1\" (Quiet)") != std::string::npos);
    }
}

TEST_CASE ("T-042 AC3 device.loadPreset is undoable", "[commands][devices][presets][vst3][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto synth = f.addInstrument (f.testSynth);
    addC4Clip (f);
    const auto gainId = f.parameterNamed (synth, "Gain").at ("id").get<std::string>();

    SECTION ("program: undo restores the parameters and program from before, redo loads it again")
    {
        f.set (synth, gainId, "normalized", 0.3);
        const auto before = f.parameters (synth);
        f.loadPreset (synth, "program:1");
        CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
        CHECK (call (d, "edit.getHistory").at ("undoDescription") == "device.loadPreset");
        CHECK (call (d, "project.get").at ("dirty") == true);

        f.undo ("device.loadPreset");
        CHECK (f.parameters (synth) == before);
        CHECK (f.instance (synth).getCurrentProgram() == 0);
        CHECK (std::abs (peakOf (renderMaster (f, f.testEngine.tempDir().file ("undone.wav"))) - 0.3f) < 0.001f);
        f.redo();
        CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
        CHECK (f.instance (synth).getCurrentProgram() == 1);
        CHECK (std::abs (peakOf (renderMaster (f, f.testEngine.tempDir().file ("redone.wav"))) - 0.125f) < 0.001f);

        // The step before it is the parameter change.
        f.undo ("device.loadPreset");
        f.undo ("device.setParameter");
        CHECK (std::abs (f.gainOf (synth) - 0.5) < 1e-6);
    }

    SECTION ("preset file: undo and redo")
    {
        f.set (synth, gainId, "normalized", 0.25);
        const auto file = f.presetRoot.path().getChildFile ("Vibe DAW/VibeTestSynth/Mine.vstpreset");
        writePresetFile (file, f.vstPreset (synth));
        f.set (synth, gainId, "normalized", 0.75);

        f.loadPreset (synth, "file:" + file.getFullPathName().toStdString());
        CHECK (std::abs (f.gainOf (synth) - 0.25) < 1e-6);
        f.undo ("device.loadPreset");
        CHECK (std::abs (f.gainOf (synth) - 0.75) < 1e-6);
        f.redo();
        CHECK (std::abs (f.gainOf (synth) - 0.25) < 1e-6);
    }

    SECTION ("inside edit.batch with other commands: one step")
    {
        call (d, "edit.batch",
              {{"commands",
                {{{"method", "device.setParameter"},
                  {"params", {{"deviceId", synth}, {"parameterId", gainId}, {"normalized", 0.9}}}},
                 {{"method", "device.loadPreset"}, {"params", {{"deviceId", synth}, {"presetId", "program:1"}}}}}}});
        pumpMessageLoop();
        CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
        f.undo ("edit.batch");
        CHECK (std::abs (f.gainOf (synth) - 0.5) < 1e-6);
    }

    SECTION ("inside a failing edit.batch: rolled back on the live plugin")
    {
        const auto history = call (d, "edit.getHistory");
        const auto before = f.parameters (synth);
        const auto r = d.dispatch (
            "edit.batch",
            {{"commands",
              {{{"method", "device.loadPreset"}, {"params", {{"deviceId", synth}, {"presetId", "program:1"}}}},
               {{"method", "device.setParameter"},
                {"params", {{"deviceId", "nope"}, {"parameterId", gainId}, {"normalized", 0.9}}}}}}});
        REQUIRE_FALSE (r.ok());
        pumpMessageLoop();
        CHECK (f.parameters (synth) == before);
        CHECK (std::abs (f.gainOf (synth) - 0.5) < 1e-6);
        CHECK (f.instance (synth).getCurrentProgram() == 0);
        CHECK (call (d, "edit.getHistory") == history);
        CHECK (std::abs (peakOf (renderMaster (f, f.testEngine.tempDir().file ("rolledback.wav"))) - 0.5f) < 0.001f);
    }

    SECTION ("undo after the device was removed and brought back")
    {
        f.loadPreset (synth, "program:1");
        call (d, "device.remove", {{"deviceId", synth}});
        pumpMessageLoop();
        f.undo ("device.remove");
        CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
        f.undo ("device.loadPreset");
        CHECK (std::abs (f.gainOf (synth) - 0.5) < 1e-6);
        f.redo();
        CHECK (std::abs (f.gainOf (synth) - 0.125) < 1e-6);
    }

    SECTION ("save after undo writes the undone state (no undo step left by the save)")
    {
        f.loadPreset (synth, "program:1");
        f.undo ("device.loadPreset");
        vibe::test::TempDir dir;
        const auto path = dir.file ("undone.vibe").getFullPathName().toStdString();
        save (f, path);
        CHECK (call (d, "edit.getHistory").at ("redoDescription") == "device.loadPreset");
        open (f, path);
        CHECK (std::abs (f.gainOf (synth) - 0.5) < 1e-6);
    }
}

TEST_CASE ("T-042 the class id of .vstpreset data is read from its header", "[presets]")
{
    using vibe::model::detail::vstPresetClassId;
    std::string data = "VST3";
    data += std::string ("\x01\x00\x00\x00", 4);
    data += "0123456789ABCDEF0123456789abcdef";
    data += std::string (8, '\0');
    CHECK (vstPresetClassId (data.data(), data.size()) == "0123456789ABCDEF0123456789abcdef");
    CHECK_FALSE (vstPresetClassId (data.data(), data.size() - 1).has_value());
    auto wrongMagic = data;
    wrongMagic[0] = 'X';
    CHECK_FALSE (vstPresetClassId (wrongMagic.data(), wrongMagic.size()).has_value());
    auto badId = data;
    badId[10] = ' ';
    CHECK_FALSE (vstPresetClassId (badId.data(), badId.size()).has_value());
    CHECK_FALSE (vstPresetClassId (nullptr, 0).has_value());
}

TEST_CASE ("T-042 the standard VST3 preset folders are absolute", "[presets]")
{
    const auto roots = vibe::model::standardVst3PresetRoots();
    CHECK (roots.size() == 3);
    for (const auto& root : roots)
        CHECK (juce::File::isAbsolutePath (root.getFullPathName()));
}
