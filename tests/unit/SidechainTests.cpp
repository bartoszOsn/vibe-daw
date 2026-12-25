// T-136: sidechains (device.setSidechain).
// AC1: the compressor on a pad with a kick track as source ducks by its static curve at each kick and not between them.
// AC2: a VST3 plugin with a sidechain bus gets the source's signal (VibeTestSidechain: input + 0.5 * sidechain).
// AC3: undo, save/open, deletion of the source and refused feedback loops.
// Also: which signal is taken (fader, mute, solo, effects, groups, returns), latency, renders of single tracks, copies,
// version.diff and live playback.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;
namespace te = tracktion;

namespace
{
constexpr double renderRate = 48000.0;
using Ids = std::vector<std::string>;

/** Inverts its input and is `latency` samples late, which it reports. */
class LateInverter final : public te::Plugin
{
public:
    explicit LateInverter (te::PluginCreationInfo info)
        : te::Plugin (info)
    {
    }
    ~LateInverter() override { notifyListenersOfDeletion(); }
    static const char* getPluginName() { return "T-136 late inverter"; }
    static constexpr const char* xmlTypeName = "t136LateInverter";
    static constexpr int latency = 333;

    juce::String getName() const override { return getPluginName(); }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getSelectableDescription() override { return getPluginName(); }
    double getLatencySeconds() override { return latency / rate; }
    void initialise (const te::PluginInitialisationInfo& info) override
    {
        rate = info.sampleRate;
        delayed = {};
        position = 0;
    }
    void deinitialise() override {}
    void applyToBuffer (const te::PluginRenderContext& context) override
    {
        for (int i = 0; i < context.bufferNumSamples; ++i)
        {
            for (int ch = 0; ch < std::min (2, context.destBuffer->getNumChannels()); ++ch)
            {
                auto& kept = delayed[static_cast<std::size_t> (ch)][static_cast<std::size_t> (position)];
                auto* const sample = context.destBuffer->getWritePointer (ch, context.bufferStartSample + i);
                *sample = -std::exchange (kept, *sample);
            }
            position = (position + 1) % latency;
        }
    }

private:
    double rate = renderRate;
    std::array<std::array<float, latency>, 2> delayed{};
    int position = 0;
};

double rms (const juce::AudioBuffer<float>& audio, double fromSecond, double toSecond, int channel = 0)
{
    const auto start = static_cast<int> (std::lround (fromSecond * renderRate));
    const auto end = static_cast<int> (std::lround (toSecond * renderRate));
    REQUIRE (end <= audio.getNumSamples());
    return static_cast<double> (audio.getRMSLevel (channel, start, end - start));
}

float maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, float gainOfB = 1.0f)
{
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    float diff = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            diff = std::max (diff, std::abs (a.getSample (ch, i) - gainOfB * b.getSample (ch, i)));
    return diff;
}

float peakOf (const juce::AudioBuffer<float>& audio)
{
    return audio.getMagnitude (0, audio.getNumSamples());
}

/** 200 ms of a 1 kHz sine at every half second. */
juce::AudioBuffer<float> kicks (double seconds, float amplitude)
{
    auto buffer = vibe::test::sineBuffer (seconds, 1000.0, renderRate, 2, amplitude);
    const auto period = static_cast<int> (renderRate / 2);
    const auto length = static_cast<int> (renderRate / 5);
    for (int start = length; start < buffer.getNumSamples(); start += period)
        buffer.clear (start, std::min (period - length, buffer.getNumSamples() - start));
    return buffer;
}

struct Fixture
{
    static constexpr double seconds = 2.0; // 4 beats at 120 BPM
    static constexpr float kickPeak = 0.5f;

    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher;
    int files = 0;

    explicit Fixture (vibe::AudioDeviceMode mode = vibe::AudioDeviceMode::none)
        : testEngine (mode)
        , dispatcher (testEngine.engine())
    {
        testEngine.engine().getPluginManager().createBuiltInType<LateInverter>();
        dispatcher.registerCustomCommand (
            {"test.addLatency", true},
            [this] (auto&, const json& params)
            {
                auto* track = vibe::model::findTrack (edit(), params.at ("trackId").get<std::string>());
                REQUIRE (track != nullptr);
                track->pluginList.insertPlugin (edit().getPluginCache().createNewPlugin (LateInverter::xmlTypeName, {}),
                                                0, nullptr);
                return json::object();
            });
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

    /** The command fails with `code` (invalid_params at `path`) and changes nothing. */
    void refused (std::string_view method, const json& params, const std::string& path,
                  ErrorCode code = ErrorCode::invalidParams)
    {
        const auto before = run ("project.get");
        const auto history = run ("edit.getHistory");
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        if (code == ErrorCode::invalidParams)
            CHECK (result.error().data.at ("path") == path);
        CHECK (run ("project.get") == before);
        CHECK (run ("edit.getHistory") == history);
    }

    te::Edit& edit() { return dispatcher.context().requireProject().edit(); }

    std::string createTrack (const std::string& kind, const std::string& name)
    {
        return run ("track.create", {{"kind", kind}, {"name", name}}).at ("track").at ("id").get<std::string>();
    }

    std::string audioTrack (const std::string& name, const juce::AudioBuffer<float>& audio)
    {
        const auto id = createTrack ("audio", name);
        const auto wav = testEngine.tempDir().file ("audio" + juce::String (++files) + ".wav");
        REQUIRE (vibe::test::writeWav (wav, audio, renderRate, 32));
        run ("clip.importAudio", {{"trackId", id}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
        return id;
    }

    std::string pad (const std::string& name = "Pad", double frequency = 300.0)
    {
        return audioTrack (name, vibe::test::sineBuffer (seconds, frequency, renderRate, 2, 0.5f));
    }
    std::string kick (const std::string& name = "Kick") { return audioTrack (name, kicks (seconds, kickPeak)); }

    std::string group (const Ids& ids, const std::string& name = "Drums")
    {
        return run ("track.group", {{"trackIds", ids}, {"name", name}}).at ("group").at ("id").get<std::string>();
    }

    std::string effect (const std::string& trackId, const std::string& pluginId)
    {
        return run ("device.addEffect", {{"trackId", trackId}, {"pluginId", pluginId}})
            .at ("device")
            .at ("id")
            .get<std::string>();
    }

    void set (const std::string& device, const std::string& parameter, double value)
    {
        run ("device.setParameter", {{"deviceId", device}, {"parameterId", parameter}, {"value", value}});
    }

    /** Reduces a kick by 15 dB: 20 dB over the threshold at 4:1. */
    std::string compressor (const std::string& trackId, const std::string& source = {})
    {
        const auto device = effect (trackId, "compressor");
        set (device, "threshold", 20.0 * std::log10 (static_cast<double> (kickPeak)) - 20.0);
        set (device, "ratio", 4.0);
        set (device, "attack", 1.0);
        set (device, "release", 30.0);
        if (!source.empty())
            sidechain (device, source);
        return device;
    }

    /** Scans VibeTestSidechain (once) and returns its plugin id. */
    std::string sidechainPlugin()
    {
        if (scannedPluginId.empty())
        {
            dispatcher.context().pluginScanner().workerExecutable =
                juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
            run ("plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_SIDECHAIN_PLUGINS_DIR).toStdString()}}});
            const auto plugins = run ("plugins.list").at ("plugins");
            for (const auto& plugin : plugins)
                if (plugin.at ("name") == "VibeTestSidechain")
                    scannedPluginId = plugin.at ("id").get<std::string>();
            REQUIRE_FALSE (scannedPluginId.empty());
        }
        return scannedPluginId;
    }

    json sidechain (const std::string& device, const json& source)
    {
        return run ("device.setSidechain", {{"deviceId", device}, {"sourceTrackId", source}}).at ("device");
    }

    void addLatency (const std::string& trackId) { run ("test.addLatency", {{"trackId", trackId}}); }

    void mute (const std::string& id, bool muted = true) { run ("track.setMute", {{"trackId", id}, {"muted", muted}}); }
    void solo (const std::string& id, bool soloed = true)
    {
        run ("track.setSolo", {{"trackId", id}, {"soloed", soloed}});
    }

    /** The device as project.get reports it, wherever it is. */
    json device (const std::string& id)
    {
        const auto project = run ("project.get");
        auto channels = project.at ("tracks");
        channels.push_back (project.at ("master"));
        for (const auto& channel : channels)
            for (const auto& found : channel.at ("devices"))
                if (found.at ("id") == id)
                    return found;
        FAIL ("no device " << id);
        return {};
    }

    /** Its source, or "". */
    std::string sourceOf (const std::string& id) { return device (id).value ("sidechainSourceTrackId", ""); }

    /** How many devices have a source stored in the project, also one that project.get hides as its track is gone. */
    int storedSources()
    {
        const std::function<int (const juce::ValueTree&)> count = [&count] (const juce::ValueTree& state)
        {
            int found = state.hasProperty (te::IDs::sidechainSourceID) ? 1 : 0;
            for (const auto& child : state)
                found += count (child);
            return found;
        };
        return count (edit().state);
    }

    /** The mix, or the given tracks alone. */
    juce::AudioBuffer<float> render (const Ids& tracks = {})
    {
        using vibe::analysis::AnalysisTarget;
        AnalysisTarget target;
        target.kind = tracks.empty() ? AnalysisTarget::Kind::master : AnalysisTarget::Kind::tracks;
        target.trackIds = tracks;
        vibe::analysis::AnalysisRenderOptions options;
        options.sampleRate = renderRate;
        auto result =
            vibe::analysis::renderForAnalysis (dispatcher.context().requireProject(), target, 0.0, 4.0, options);
        INFO (result.message);
        REQUIRE (result.ok());
        return std::move (result.audio);
    }

private:
    std::string scannedPluginId;
};

/** How much quieter `ducked` is than `dry` at kick `index`, and in the pause behind it. */
struct Ducking
{
    double atKick;
    double between;
};

Ducking duckingAt (const juce::AudioBuffer<float>& ducked, const juce::AudioBuffer<float>& dry, int index)
{
    const auto start = 0.5 * index;
    const auto reduction = [&] (double from, double to)
    { return -20.0 * std::log10 (rms (ducked, start + from, start + to) / rms (dry, start + from, start + to)); };
    return {reduction (0.08, 0.19), reduction (0.4, 0.49)};
}

void checkDucked (const juce::AudioBuffer<float>& ducked, const juce::AudioBuffer<float>& dry, double expectedDb = 15.0)
{
    for (int i = 0; i < 4; ++i)
    {
        const auto ducking = duckingAt (ducked, dry, i);
        INFO ("kick " << i << ": " << ducking.atKick << " dB, then " << ducking.between << " dB");
        CHECK (std::abs (ducking.atKick - expectedDb) < 1.5);
        CHECK (std::abs (ducking.between) < 0.5);
    }
}
} // namespace

TEST_CASE ("T-136 AC1 a compressor with a kick track as source ducks a pad by its static curve at each kick",
           "[sidechain]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto dry = f.render ({pad});
    const auto kick = f.kick();
    const auto device = f.compressor (pad);
    f.run ("mixer.setVolume", {{"trackId", kick}, {"volumeDb", -100.0}}); // taken in front of the fader

    // Without a sidechain the pad reacts to itself: always as loud, so always reduced.
    CHECK (duckingAt (f.render(), dry, 1).between > 10.0);

    CHECK (f.device (device).at ("supportsSidechain") == true);
    CHECK (f.sidechain (device, kick).at ("sidechainSourceTrackId") == kick);
    checkDucked (f.render(), dry);

    // The settings apply to the level of the kick: 20 dB over the threshold at 2:1.
    f.set (device, "ratio", 2.0);
    checkDucked (f.render(), dry, 10.0);
}

TEST_CASE ("T-136 a source triggers whatever its fader, mute and any solo, and is not heard when it is silent",
           "[sidechain][mixer]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto dry = f.render ({pad});
    const auto kick = f.kick();
    const auto other = f.createTrack ("midi", "Other");
    const auto room = f.createTrack ("return", "Room");
    f.run ("send.add", {{"trackId", kick}, {"returnTrackId", room}});
    f.run ("send.add", {{"trackId", kick}, {"returnTrackId", f.createTrack ("return", "Pre")}, {"preFader", true}});
    f.compressor (pad, kick);

    const auto ducked = f.render ({pad}); // the kick is not part of this render, but the pad sounds as in the mix
    checkDucked (ducked, dry);

    f.mute (kick);
    CHECK (maxDifference (f.render(), ducked) < 1.0e-6f); // also no sends
    CHECK (maxDifference (f.render ({pad}), ducked) < 1.0e-6f);
    f.mute (kick, false);
    CHECK (maxDifference (f.render(), ducked) > 0.1f);

    f.solo (pad);
    CHECK (maxDifference (f.render(), ducked) < 1.0e-6f);
    f.solo (pad, false);
    f.solo (other);
    CHECK (peakOf (f.render()) < 1.0e-6f);
    f.solo (other, false);

    // Behind the source's effects: 6 dB more there is 4.5 dB more reduction.
    f.set (f.effect (kick, "compressor"), "threshold", 0.0);
    CHECK (maxDifference (f.render ({pad}), ducked) < 1.0e-6f);
    const auto gain = f.effect (kick, "compressor");
    f.set (gain, "threshold", 0.0);
    f.set (gain, "makeup", 6.0);
    checkDucked (f.render ({pad}), dry, 19.5);
}

TEST_CASE ("T-136 groups and returns as sources, and devices on groups, returns and the master", "[sidechain][groups]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto dry = f.render ({pad});
    const auto kick = f.kick();
    const auto hat = f.pad ("Hat", 5000.0); // steady: as a source it would hold the pad down between the kicks
    f.mute (hat);

    SECTION ("a group is the sum of its tracks that are not muted, also while the group is silent")
    {
        const auto inner = f.group ({kick, hat}, "Inner");
        const auto drums = f.group ({inner});
        const auto room = f.createTrack ("return", "Room");
        f.run ("send.add", {{"trackId", kick}, {"returnTrackId", room}});
        f.compressor (pad, drums);
        const auto ducked = f.render ({pad});
        checkDucked (ducked, dry);

        f.mute (drums);
        CHECK (maxDifference (f.render(), ducked) < 1.0e-6f); // neither the group nor the kick's send is heard
        CHECK (maxDifference (f.render ({pad}), ducked) < 1.0e-6f);
        f.mute (inner); // now nothing goes into the source
        CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
        f.mute (inner, false);
        f.mute (drums, false);
        f.solo (pad);
        CHECK (maxDifference (f.render(), ducked) < 1.0e-6f);
    }
    SECTION ("a solo inside a source group silences the group's other tracks")
    {
        const auto drums = f.group ({kick, hat});
        f.mute (hat, false);
        f.compressor (pad, drums);
        f.solo (kick);
        CHECK (maxDifference (f.render(), f.render ({kick})) < 1.0e-5f);
    }
    SECTION ("a return track with what is sent to it")
    {
        const auto room = f.createTrack ("return", "Room");
        f.run ("send.add", {{"trackId", kick}, {"returnTrackId", room}});
        f.compressor (pad, room);
        const auto ducked = f.render ({pad});
        checkDucked (ducked, dry);
        f.mute (room);
        CHECK (maxDifference (f.render(),
                              [&]
                              {
                                  f.run ("mixer.setVolume", {{"trackId", room}, {"volumeDb", -100.0}});
                                  f.mute (room, false);
                                  return f.render();
                              }()) < 1.0e-6f);
    }
    SECTION ("a source inside the group that the device is on")
    {
        const auto all = f.group ({pad, kick}, "All");
        f.mute (kick);
        f.compressor (all, kick);
        checkDucked (f.render(), dry);
        checkDucked (f.render ({all}), dry);
        checkDucked (f.render ({pad}), dry, 0.0); // without the group's devices
    }
    SECTION ("on the master")
    {
        f.mute (kick);
        const auto first = f.compressor ("master", kick);
        checkDucked (f.render(), dry);
        // The next device gets the mix only, not the signal of the source.
        f.run ("device.setBypass", {{"deviceId", first}, {"bypassed", true}});
        CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
        f.set (f.effect ("master", "compressor"), "threshold", 0.0);
        CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
    }
    SECTION ("on a return track")
    {
        const auto room = f.createTrack ("return", "Room");
        f.run ("send.add", {{"trackId", pad}, {"returnTrackId", room}, {"preFader", true}});
        f.run ("mixer.setVolume", {{"trackId", pad}, {"volumeDb", -100.0}});
        f.mute (kick);
        f.compressor (room, kick);
        checkDucked (f.render(), dry);
    }
}

TEST_CASE ("T-136 AC2 a VST3 plugin with a sidechain bus gets the source's signal", "[sidechain][vst3]")
{
    Fixture f;
    auto stereo = vibe::test::sineBuffer (Fixture::seconds, 300.0, renderRate, 2, 0.25f);
    stereo.applyGain (1, 0, stereo.getNumSamples(), 0.5f);
    const auto pad = f.audioTrack ("Pad", stereo);
    auto left = kicks (Fixture::seconds, 0.4f);
    left.applyGain (1, 0, left.getNumSamples(), -0.25f);
    const auto kick = f.audioTrack ("Kick", left);
    const auto dry = f.render ({pad});
    const auto source = f.render ({kick});
    REQUIRE (peakOf (source) > 0.3f);

    /** The pad and `gain` times the kick, each side of both on its own channel. */
    const auto expected = [&] (float gain)
    {
        auto sum = dry;
        for (int ch = 0; ch < 2; ++ch)
            sum.addFrom (ch, 0, source, ch, 0, sum.getNumSamples(), gain);
        return sum;
    };

    const auto device = f.effect (pad, f.sidechainPlugin());
    CHECK (f.device (device).at ("supportsSidechain") == true);
    CHECK_FALSE (f.device (device).contains ("sidechainSourceTrackId"));
    CHECK (maxDifference (f.render ({pad}), dry) < 1.0e-6f);

    f.sidechain (device, kick);
    CHECK (maxDifference (f.render ({pad}), expected (0.5f)) < 1.0e-6f);
    f.mute (kick);
    CHECK (maxDifference (f.render(), expected (0.5f)) < 1.0e-6f);

    // A second plugin gets the first one's output on its input and only its own source on the sidechain bus.
    const auto second = f.effect (pad, f.sidechainPlugin());
    CHECK (maxDifference (f.render ({pad}), expected (0.5f)) < 1.0e-6f);
    f.sidechain (second, kick);
    CHECK (maxDifference (f.render ({pad}), expected (1.0f)) < 1.0e-6f);

    f.run ("device.setBypass", {{"deviceId", device}, {"bypassed", true}});
    CHECK (maxDifference (f.render ({pad}), expected (0.5f)) < 1.0e-6f);
    f.sidechain (second, nullptr);
    CHECK (maxDifference (f.render ({pad}), dry) < 1.0e-6f);
}

TEST_CASE ("T-136 the source's signal is aligned with the device's track when either is late", "[sidechain][latency]")
{
    Fixture f;
    const auto plugin = f.sidechainPlugin();
    const auto first = f.pad ("First");
    const auto dry = f.render ({first});

    /** The render is `gain` times the dry signal, from its first sample on. */
    const auto isDryTimes = [&dry] (const juce::AudioBuffer<float>& audio, float gain)
    { return maxDifference (audio, dry, gain) < 1.0e-5f; };

    SECTION ("a late source")
    {
        const auto source = f.pad ("Source");
        f.addLatency (source);
        f.sidechain (f.effect (first, plugin), source);
        CHECK (isDryTimes (f.render ({first}), 0.5f)); // x - 0.5 x
    }
    SECTION ("a late device track")
    {
        const auto source = f.pad ("Source");
        f.addLatency (first);
        f.sidechain (f.effect (first, plugin), source);
        CHECK (isDryTimes (f.render ({first}), -0.5f)); // -x + 0.5 x
    }
    SECTION ("a chain: first listens to second, second to a late third")
    {
        const auto second = f.pad ("Second");
        const auto third = f.pad ("Third");
        f.addLatency (third);
        // Both directions of the track list, as the graph is built in its order.
        const auto reversed = GENERATE (false, true);
        if (reversed)
        {
            f.run ("track.move", {{"trackId", third}, {"index", 0}});
            f.run ("track.move", {{"trackId", first}, {"index", 2}});
        }
        f.sidechain (f.effect (first, plugin), second);
        f.sidechain (f.effect (second, plugin), third);
        CHECK (isDryTimes (f.render ({first}), 1.25f)); // x + 0.5 (x - 0.5 x)
        f.run ("mixer.setVolume", {{"trackId", second}, {"volumeDb", -100.0}});
        f.mute (third);
        CHECK (isDryTimes (f.render(), 1.25f));
    }
    SECTION ("a return that gets a late signal")
    {
        const auto source = f.pad ("Source");
        const auto room = f.createTrack ("return", "Room");
        f.addLatency (source);
        f.run ("send.add", {{"trackId", source}, {"returnTrackId", room}});
        f.sidechain (f.effect (first, plugin), room);
        CHECK (isDryTimes (f.render ({first}), 0.5f));
    }
}

TEST_CASE ("T-136 renders of single tracks keep their sidechains", "[sidechain][analysis]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto dry = f.render ({pad});
    const auto kick = f.kick();
    const auto device = f.compressor (pad, kick);
    const auto ducked = f.render ({pad});
    const auto kickAlone = f.render ({kick});
    checkDucked (ducked, dry);

    // Listed too, the source is heard, once.
    auto sum = ducked;
    for (int ch = 0; ch < 2; ++ch)
        sum.addFrom (ch, 0, kickAlone, ch, 0, sum.getNumSamples());
    CHECK (maxDifference (f.render ({pad, kick}), sum) < 1.0e-5f);

    // The source is in a group, is a group with a rendered track in it, or is next to the device's track in a group.
    const auto drums = f.group ({kick});
    CHECK (maxDifference (f.render ({pad}), ducked) < 1.0e-6f);
    f.sidechain (device, drums);
    CHECK (maxDifference (f.render ({pad}), ducked) < 1.0e-6f);
    CHECK (maxDifference (f.render ({pad, kick}), sum) < 1.0e-5f);
    CHECK (maxDifference (f.render ({kick}), kickAlone) < 1.0e-6f);
    f.run ("mixer.setVolume", {{"trackId", drums}, {"volumeDb", -20.0}});
    f.mute (drums);
    CHECK (maxDifference (f.render ({pad, kick}), sum) < 1.0e-5f);

    const auto file = f.testEngine.tempDir().file ("stem.wav").getFullPathName().toStdString();
    f.run ("export.audio",
           {{"path", file}, {"format", "wav"}, {"bitDepth", "32f"}, {"trackIds", {pad}}, {"start", 0}, {"end", 4}});
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (juce::File (file)));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> exported (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&exported, 0, exported.getNumSamples(), 0, true, true));
    CHECK (maxDifference (exported, ducked) < 1.0e-6f);
}

TEST_CASE ("T-136 which tracks a render lists does not change what a source group plays",
           "[sidechain][analysis][groups]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto dry = f.render ({pad});
    const auto kick = f.kick();
    const auto hat = f.pad ("Hat", 5000.0); // steady: heard in the source it would hold the pad down between the kicks
    const auto hatAlone = f.render ({hat});
    const auto kickAlone = f.render ({kick});
    f.mute (hat);

    /** The sum of these renders. */
    const auto sumOf = [] (juce::AudioBuffer<float> sum, const juce::AudioBuffer<float>& other)
    {
        for (int ch = 0; ch < 2; ++ch)
            sum.addFrom (ch, 0, other, ch, 0, sum.getNumSamples());
        return sum;
    };

    SECTION ("a listed track that is muted in the source group is heard, but not in the source")
    {
        const auto drums = f.group ({kick, hat});
        f.compressor (pad, drums);
        const auto ducked = f.render ({pad});
        checkDucked (ducked, dry);
        CHECK (maxDifference (f.render ({pad, hat}), sumOf (ducked, hatAlone)) < 1.0e-5f);
        f.mute (drums);
        CHECK (maxDifference (f.render ({pad, hat}), sumOf (ducked, hatAlone)) < 1.0e-5f);
        CHECK (maxDifference (f.render ({pad, kick}), sumOf (ducked, kickAlone)) < 1.0e-5f);
        CHECK (maxDifference (f.render ({pad, drums}), sumOf (ducked, kickAlone)) < 1.0e-5f);
    }
    SECTION ("a listed track in a muted inner group does not bring back the tracks next to it")
    {
        const auto empty = f.createTrack ("midi", "Empty");
        f.mute (hat, false);
        const auto inner = f.group ({hat, empty}, "Inner");
        f.mute (inner);
        const auto drums = f.group ({kick, inner});
        f.compressor (pad, drums);
        const auto ducked = f.render ({pad});
        checkDucked (ducked, dry);
        CHECK (maxDifference (f.render ({pad, empty}), ducked) < 1.0e-6f);
        CHECK (maxDifference (f.render ({pad, inner}), sumOf (ducked, hatAlone)) < 1.0e-5f);
        CHECK (maxDifference (f.render ({pad, hat}), sumOf (ducked, hatAlone)) < 1.0e-5f);
    }
    SECTION ("a listed track that is a muted source itself is heard, but not its sends to another source")
    {
        const auto room = f.createTrack ("return", "Room");
        const auto preFader = GENERATE (false, true);
        f.run ("send.add", {{"trackId", hat}, {"returnTrackId", room}, {"preFader", preFader}});
        f.run ("send.add", {{"trackId", kick}, {"returnTrackId", room}});
        const auto onPad = f.compressor (pad, room);
        const auto ducked = f.render ({pad});
        checkDucked (ducked, dry);
        CHECK (maxDifference (f.render ({pad, hat}), sumOf (ducked, hatAlone)) < 1.0e-5f);

        // Now the hat is a source as well, of a device on the kick that does nothing.
        const auto onKick = f.compressor (kick, hat);
        f.set (onKick, "threshold", 0.0);
        CHECK (maxDifference (f.render ({pad, hat}), sumOf (ducked, hatAlone)) < 1.0e-5f);
        CHECK (f.sourceOf (onPad) == room);
    }
}

namespace
{
/** The pad listens to the return Room, which gets the kick and what a test adds. Everything but the pad is inaudible in
    the mix, by the faders of Room and of the group Off around the rest, which change no send. So the mix has to be the
    render of the pad. The hat is in Inner, in Middle, in Off; it is steady: what it sends holds the pad down between
   the kicks. */
struct SendersFixture : Fixture
{
    const std::string padTrack = pad();
    const juce::AudioBuffer<float> dry = render ({padTrack});
    const std::string kickTrack = kick();
    const std::string hat = pad ("Hat", 5000.0);
    const juce::AudioBuffer<float> hatAlone = render ({hat});
    const std::string room = createTrack ("return", "Room");
    const std::string inner = group ({hat}, "Inner");
    const std::string middle = group ({inner}, "Middle");
    const std::string off = group ({kickTrack, middle}, "Off");

    SendersFixture()
    {
        send (kickTrack);
        compressor (padTrack, room);
        volume (room, -100.0);
        volume (off, -100.0);
    }

    void send (const std::string& track, bool preFader = false)
    {
        run ("send.add", {{"trackId", track}, {"returnTrackId", room}, {"preFader", preFader}});
    }
    void volume (const std::string& track, double db)
    {
        run ("mixer.setVolume", {{"trackId", track}, {"volumeDb", db}});
    }
    void automate (const std::string& track, const std::string& target, double from, double to)
    {
        run ("automation.setPoints", {{"trackId", track},
                                      {"target", target},
                                      {"points", {{{"beat", 0}, {"value", from}}, {{"beat", 4}, {"value", to}}}}});
    }

    static juce::AudioBuffer<float> sumOf (juce::AudioBuffer<float> sum, const juce::AudioBuffer<float>& other)
    {
        for (int ch = 0; ch < 2; ++ch)
            sum.addFrom (ch, 0, other, ch, 0, sum.getNumSamples());
        return sum;
    }
};
} // namespace

TEST_CASE ("T-136 a group that a render leaves out silences the sends of the tracks in it if it is muted",
           "[sidechain][analysis][groups]")
{
    SendersFixture f;
    const auto kickAlone = f.render ({f.kickTrack});
    f.send (f.hat);
    CHECK (duckingAt (f.render ({f.padTrack}), f.dry, 1).between > 10.0); // the hat sends
    for (const auto& muted : {f.hat, f.inner, f.middle})
    {
        INFO ("muted: " << (muted == f.hat ? "hat" : muted == f.inner ? "inner" : "middle"));
        f.mute (muted);
        const auto ducked = f.render ({f.padTrack});
        checkDucked (ducked, f.dry);
        CHECK (maxDifference (f.render(), ducked) < 1.0e-6f);
        CHECK (maxDifference (f.render ({f.padTrack, f.kickTrack}), f.sumOf (ducked, kickAlone)) < 1.0e-5f);
        CHECK (maxDifference (f.render ({f.padTrack, f.hat}), f.sumOf (ducked, f.hatAlone)) < 1.0e-5f);
        // A track that is muted itself is not in the sum of its group.
        CHECK (maxDifference (f.render ({f.padTrack, f.inner}),
                              muted == f.hat ? ducked : f.sumOf (ducked, f.hatAlone)) < 1.0e-5f);
        f.mute (muted, false);
    }
}

TEST_CASE ("T-136 a render of single tracks is the mix for every combination of mutes", "[sidechain][analysis][groups]")
{
    SendersFixture f;
    f.send (f.hat, true);
    f.send (f.inner);
    const Ids muteable{f.hat, f.inner, f.middle};
    for (unsigned mask = 0; mask < (1u << muteable.size()); ++mask)
    {
        for (std::size_t i = 0; i < muteable.size(); ++i)
            f.mute (muteable[i], (mask >> i & 1u) != 0);
        INFO ("mutes " << mask);
        CHECK (maxDifference (f.render(), f.render ({f.padTrack})) < 1.0e-6f);
    }
}

TEST_CASE ("T-136 a render of single tracks is the mix without solos, whatever the groups that it leaves out do",
           "[sidechain][analysis][groups]")
{
    SendersFixture f;

    SECTION ("a listed or left out group that is a source itself")
    {
        f.send (f.hat);
        // Middle is the source of a device on the kick that does nothing: muted, it goes on playing for it.
        f.set (f.compressor (f.kickTrack, f.middle), "threshold", 0.0);
        for (const auto& muted : {f.inner, f.middle, f.off})
        {
            f.mute (muted);
            CHECK (maxDifference (f.render(), f.render ({f.padTrack})) < 1.0e-6f);
            f.mute (muted, false);
        }
    }
    SECTION ("faders, pans and their automation, of tracks and of groups that are left out")
    {
        const auto groupSends = GENERATE (false, true);
        f.send (f.hat);
        if (groupSends)
            f.send (f.inner);
        f.volume (f.middle, -12.0);
        f.run ("mixer.setPan", {{"trackId", f.middle}, {"pan", 0.5}});
        const auto before = f.render ({f.padTrack});
        CHECK (maxDifference (f.render(), before) < 1.0e-6f);

        f.automate (f.middle, "volume", -40.0, 0.0); // behind every send
        f.automate (f.middle, "pan", -1.0, 1.0);
        CHECK (maxDifference (f.render ({f.padTrack}), before) < 1.0e-6f);
        CHECK (maxDifference (f.render(), before) < 1.0e-6f);

        f.automate (f.inner, "volume", -40.0, 0.0); // in front of the group's own send only
        const auto groupFaded = f.render ({f.padTrack});
        CHECK ((maxDifference (groupFaded, before) > 0.01f) == groupSends);
        CHECK (maxDifference (f.render(), groupFaded) < 1.0e-6f);

        f.automate (f.hat, "volume", -40.0, 0.0);
        f.automate (f.hat, "send:" + f.room, -20.0, 0.0);
        const auto faded = f.render ({f.padTrack});
        CHECK (maxDifference (faded, groupFaded) > 0.01f);
        CHECK (maxDifference (f.render(), faded) < 1.0e-6f);
    }
    SECTION ("a solo changes the mix, but no render of single tracks")
    {
        f.send (f.hat);
        f.send (f.inner);
        f.mute (f.middle);
        const auto ducked = f.render ({f.padTrack});
        CHECK (maxDifference (f.render(), ducked) < 1.0e-6f);
        for (const auto& soloed : {f.padTrack, f.kickTrack, f.hat, f.inner, f.middle, f.off})
        {
            f.solo (soloed);
            CHECK (maxDifference (f.render ({f.padTrack}), ducked) < 1.0e-6f);
            CHECK (maxDifference (f.render ({f.padTrack, f.hat}), f.sumOf (ducked, f.hatAlone)) < 1.0e-5f);
            f.solo (soloed, false);
        }
    }
}

TEST_CASE ("T-136 a listed return track is silent, also if it is a source", "[sidechain][analysis]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto dry = f.render ({pad});
    const auto kick = f.kick();
    const auto room = f.createTrack ("return", "Room");
    f.run ("send.add", {{"trackId", kick}, {"returnTrackId", room}});
    f.compressor (pad, room);
    const auto ducked = f.render ({pad});
    checkDucked (ducked, dry);
    CHECK (maxDifference (f.render ({pad, room}), ducked) < 1.0e-6f);
    CHECK (peakOf (f.render ({room})) < 1.0e-6f);

    // Nor is the source of a device on the return heard.
    const auto snare = f.kick ("Snare");
    f.compressor (room, snare);
    CHECK (peakOf (f.render ({room})) < 1.0e-6f);
}

TEST_CASE ("T-136 opening a project removes sidechains without a source and feedback loops", "[sidechain][project]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto kick = f.kick();
    const auto bass = f.pad ("Bass", 80.0);
    const auto onPad = f.compressor (pad, kick);
    const auto onKick = f.compressor (kick);
    const auto onBass = f.compressor (bass, kick);
    const auto onMaster = f.compressor ("master", kick);
    const auto folder = f.testEngine.tempDir().file ("Old.vibe");
    f.run ("project.save", {{"path", folder.getFullPathName().toStdString()}});

    // As an older Vibe can leave it: it ignores sidechains, so it neither removes nor checks them.
    const auto editFile = folder.getChildFile (vibe::model::projectFiles::editFileName);
    auto state = juce::ValueTree::fromXml (editFile.loadFileAsString());
    REQUIRE (state.isValid());
    const auto setSource = [&state] (const std::string& device, const std::string& source)
    {
        const std::function<bool (juce::ValueTree)> visit = [&] (juce::ValueTree node)
        {
            if (node.hasType (te::IDs::PLUGIN) && node.getProperty (te::IDs::id).toString() == juce::String (device))
            {
                node.setProperty (te::IDs::sidechainSourceID, juce::String (source), nullptr);
                return true;
            }
            return std::any_of (node.begin(), node.end(), visit);
        };
        REQUIRE (visit (state));
    };
    setSource (onKick, pad);         // a loop with the device on the pad
    setSource (onMaster, "9999999"); // a deleted track
    REQUIRE (editFile.replaceWithText (state.toXmlString()));

    f.run ("project.new");
    f.run ("project.open", {{"path", folder.getFullPathName().toStdString()}});
    CHECK (f.sourceOf (onPad) == ""); // the first one in the loop
    CHECK (f.sourceOf (onKick) == pad);
    CHECK (f.sourceOf (onBass) == kick); // listens to the loop, but is not in it
    CHECK (f.sourceOf (onMaster) == "");
    CHECK (f.run ("project.get").at ("dirty") == false);
    CHECK (f.run ("edit.getHistory").at ("canUndo") == false);
    const auto& devices = f.edit().getMasterPluginList();
    CHECK (std::none_of (devices.begin(), devices.end(), [] (const te::Plugin* plugin)
                         { return plugin->state.hasProperty (te::IDs::sidechainSourceID); }));
}

TEST_CASE ("T-136 AC3 undo, redo, save and open keep the sidechain", "[sidechain][undo][project]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto kick = f.kick();
    const auto other = f.kick ("Other");
    const auto device = f.compressor (pad);
    const auto without = f.run ("project.get");
    const auto undoSteps = [&f]
    { return f.dispatcher.context().project()->undoManager().getUndoDescriptions().size(); };

    f.sidechain (device, kick);
    const auto sound = f.render();
    CHECK (f.run ("edit.undo").at ("description") == "device.setSidechain");
    CHECK (f.run ("project.get") == without);
    CHECK (maxDifference (f.render(), sound) > 0.1f);
    f.run ("edit.redo");
    CHECK (f.sourceOf (device) == kick);
    CHECK (maxDifference (f.render(), sound) < 1.0e-6f);

    f.sidechain (device, other);
    f.run ("edit.undo");
    CHECK (f.sourceOf (device) == kick);

    const auto file = f.testEngine.tempDir().file ("Sidechain.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", file}});
    f.run ("project.new");
    f.run ("project.open", {{"path", file}});
    CHECK (f.sourceOf (device) == kick);
    CHECK (maxDifference (f.render(), sound) < 1.0e-6f);

    const auto steps = undoSteps();
    f.sidechain (device, kick); // no change, also with the id read from the file
    CHECK (undoSteps() == steps);
    CHECK_FALSE (f.sidechain (device, nullptr).contains ("sidechainSourceTrackId"));
    CHECK (undoSteps() == steps + 1);
    f.sidechain (device, nullptr);
    CHECK (undoSteps() == steps + 1);
    f.run ("edit.undo");
    CHECK (f.sourceOf (device) == kick);
}

TEST_CASE ("T-136 AC3 deleting the source removes the sidechain in the same undo step", "[sidechain][undo][tracks]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto kick = f.kick();
    const auto device = f.compressor (pad, kick);
    const auto onMaster = f.compressor ("master", kick);
    const auto drums = f.group ({kick});

    const auto check = [&] (const std::string& method, const std::string& deleted)
    {
        const auto before = f.run ("project.get");
        const auto sound = f.render();
        CHECK (f.storedSources() == 2);
        f.run (method, {{"trackId", deleted}});
        CHECK (f.storedSources() == 0);
        CHECK (f.sourceOf (device) == "");
        CHECK (f.sourceOf (onMaster) == "");
        f.run ("edit.undo");
        CHECK (f.run ("project.get") == before);
        CHECK (f.storedSources() == 2);
        CHECK (maxDifference (f.render(), sound) < 1.0e-6f);
        f.run ("edit.redo");
        CHECK (f.sourceOf (device) == "");
        CHECK (f.storedSources() == 0);
        f.run ("edit.undo");
        CHECK (f.sourceOf (device) != "");
    };
    check ("track.delete", kick);
    check ("track.delete", drums); // the source is inside
    f.run ("track.ungroup", {{"trackId", drums}});
    CHECK (f.sourceOf (device) == kick);
    f.run ("edit.undo");

    f.sidechain (device, drums);
    f.sidechain (onMaster, drums);
    check ("track.delete", drums);
    check ("track.ungroup", drums);
}

TEST_CASE ("T-136 AC3 feedback loops are refused", "[sidechain][tracks]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto kick = f.kick();
    const auto bass = f.pad ("Bass", 80.0);
    const auto room = f.createTrack ("return", "Room");
    const auto onPad = f.compressor (pad);
    const auto refuse = [&f] (const std::string& device, const std::string& source)
    { f.refused ("device.setSidechain", {{"deviceId", device}, {"sourceTrackId", source}}, "params.sourceTrackId"); };

    refuse (onPad, pad);
    refuse (onPad, "master");
    refuse (f.compressor ("master"), "master");

    // The groups around the device's track, but not a track next to it or a group that its own group listens to.
    const auto inner = f.group ({pad, bass}, "Inner");
    const auto outer = f.group ({inner}, "Outer");
    refuse (onPad, inner);
    refuse (onPad, outer);
    f.sidechain (onPad, bass);

    // A return it sends to, itself or through its group.
    f.run ("send.add", {{"trackId", outer}, {"returnTrackId", room}});
    refuse (onPad, room);
    f.sidechain (f.compressor (room), pad); // the other way round is no loop

    // Through other sidechains, also when the device is bypassed.
    const auto onKick = f.compressor (kick, pad);
    f.run ("device.setBypass", {{"deviceId", onKick}, {"bypassed", true}});
    refuse (onPad, kick);
    const auto onBass = f.compressor (bass);
    refuse (onBass, pad); // the pad listens to the bass
    refuse (onBass, kick);

    // Moves and sends that would close a loop.
    f.sidechain (onPad, nullptr);
    f.sidechain (onKick, inner);
    f.refused ("track.move", {{"trackId", kick}, {"parentId", inner}, {"index", 2}}, "params.parentId");
    f.run ("track.move", {{"trackId", kick}, {"parentId", outer}, {"index", 1}}); // next to it is fine
    f.run ("edit.undo");
    const auto echo = f.createTrack ("return", "Echo");
    f.sidechain (onKick, echo);
    f.refused ("send.add", {{"trackId", kick}, {"returnTrackId", echo}}, "params.returnTrackId");
    f.run ("send.add", {{"trackId", bass}, {"returnTrackId", echo}});
    f.sidechain (onKick, nullptr);
    f.run ("send.add", {{"trackId", kick}, {"returnTrackId", echo}});
}

TEST_CASE ("T-136 device.setSidechain refuses devices without a sidechain and unknown ids", "[sidechain][commands]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto kick = f.kick();
    const auto device = f.compressor (pad);
    const auto eq = f.effect (pad, "eq");
    CHECK_FALSE (f.device (eq).contains ("supportsSidechain"));

    const auto refuse = [&f] (const json& params, ErrorCode code)
    { f.refused ("device.setSidechain", params, "params.sourceTrackId", code); };
    refuse ({{"deviceId", eq}, {"sourceTrackId", kick}}, ErrorCode::notSupported);
    refuse ({{"deviceId", "999999"}, {"sourceTrackId", kick}}, ErrorCode::deviceNotFound);
    refuse ({{"deviceId", device}, {"sourceTrackId", "999999"}}, ErrorCode::trackNotFound);
    refuse ({{"deviceId", device}, {"sourceTrackId", ""}}, ErrorCode::trackNotFound);
    refuse ({{"deviceId", device}}, ErrorCode::invalidParams);
    f.sidechain (eq, nullptr); // nothing to remove
}

TEST_CASE ("T-136 copies of tracks listen to the copy of their source if it is copied too", "[sidechain][tracks]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto kick = f.kick();
    const auto device = f.compressor (pad, kick);

    /** The source of the device on the copy with this name. */
    const auto sourceOfCopy = [] (const json& tracks, const std::string& name) -> std::string
    {
        for (const auto& track : tracks)
            if (track.at ("name") == name)
                return track.at ("devices").at (0).value ("sidechainSourceTrackId", "");
        return "no copy";
    };
    const auto idOf = [] (const json& tracks, const std::string& name) -> std::string
    {
        for (const auto& track : tracks)
            if (track.at ("name") == name)
                return track.at ("id");
        return "no copy";
    };

    auto copies = f.run ("track.duplicate", {{"trackIds", {pad}}}).at ("tracks");
    CHECK (sourceOfCopy (copies, "Pad") == kick);
    f.run ("edit.undo");
    copies = f.run ("track.duplicate", {{"trackIds", {pad, kick}}}).at ("tracks");
    CHECK (idOf (copies, "Kick") != kick);
    CHECK (sourceOfCopy (copies, "Pad") == idOf (copies, "Kick"));
    CHECK (f.sourceOf (device) == kick);
    f.run ("edit.undo");
    f.run ("edit.redo");
    CHECK (sourceOfCopy (f.run ("project.get").at ("tracks"), "Pad") == kick); // the original comes first
    f.run ("edit.undo");

    const auto all = f.group ({pad, kick}, "All");
    copies = f.run ("track.duplicate", {{"trackIds", {all}}}).at ("tracks");
    CHECK (sourceOfCopy (copies, "Pad") == idOf (copies, "Kick"));
}

TEST_CASE ("T-136 version.diff reports sidechains", "[sidechain][versions]")
{
    Fixture f;
    const auto pad = f.pad();
    const auto kick = f.kick();
    const auto device = f.compressor (pad);
    f.run ("project.save", {{"path", f.testEngine.tempDir().file ("Diff.vibe").getFullPathName().toStdString()}});
    const auto version = f.run ("version.save", {{"name", "before"}}).at ("version").at ("id");
    f.sidechain (device, kick);

    const auto changes = f.run ("version.diff", {{"from", version}, {"to", "current"}}).at ("changes");
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].at ("kind") == "deviceSidechain");
    CHECK (changes[0].at ("deviceId") == device);
    CHECK (changes[0].at ("trackId") == pad);
    CHECK (changes[0].at ("toText") == kick);
    CHECK_FALSE (changes[0].contains ("fromText"));
    CHECK (changes[0].at ("description") == "Device \"Compressor\" on track \"Pad\" listens to \"Kick\" (sidechain)");
}

TEST_CASE ("T-136 live playback ducks, also from a muted source, and follows changes while it plays",
           "[sidechain][playback]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto pad = f.pad();
    const auto kick = f.audioTrack ("Kick", vibe::test::sineBuffer (Fixture::seconds, 1000.0, renderRate, 2, 0.5f));
    const auto drums = f.group ({kick});
    const auto device = f.compressor (pad, kick);
    f.run ("transport.setLoop", {{"enabled", true}, {"start", 0}, {"length", 4}});
    f.run ("transport.play");

    const auto reduction = [&]
    {
        const auto data = f.run ("live.getData", {{"deviceId", device}});
        return data.at ("gainReductionDb").get<double>();
    };
    /** Waits for the graph to follow; the measured value may include the time before the change. */
    const auto reaches = [&] (double expected)
    {
        double last = 0.0;
        for (int i = 0; i < 20; ++i)
        {
            last = reduction();
            if (std::abs (last - expected) < 1.5)
                return true;
        }
        UNSCOPED_INFO ("reduction " << last << " dB");
        return false;
    };
    CHECK (reaches (15.0));
    f.mute (kick);
    pumpMessageLoop (300);
    CHECK (reduction() == Catch::Approx (15.0).margin (1.5));
    f.sidechain (device, drums); // the kick itself is muted: nothing in the group
    CHECK (reaches (0.0));
    f.mute (kick, false);
    CHECK (reaches (15.0));
    f.mute (drums);
    pumpMessageLoop (300);
    CHECK (reduction() == Catch::Approx (15.0).margin (1.5));
    f.solo (pad);
    pumpMessageLoop (300);
    CHECK (reduction() == Catch::Approx (15.0).margin (1.5));
    f.run ("transport.stop");
}
