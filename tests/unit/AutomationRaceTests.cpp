// T-216: automation points change while the audio thread plays them (local patch of Tracktion's AutomationCurveSource
// in cmake/Dependencies.cmake).
// AC1: a thread that evaluates the automation as the audio thread does, against point edits: no crash, no wrong value.
// AC2: random edits, undo and redo during real playback. 3 s here; VIBE_AUTOMATION_STRESS_SECONDS=60 for a long run.
// T-230 AC1: the same as T-216 AC1 with the commands themselves: set, remove, undo and redo, also of a batch.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr auto gainParameterId = "894136413"; // VibeTestGain's gain

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

json point (double beat, double value)
{
    return json{{"beat", beat}, {"value", value}};
}

struct Target
{
    std::string trackId;
    std::string target;
    double minimum = 0.0;
    double maximum = 1.0;
};

/** A project with an audio track (sine clip, send, compressor, VibeTestGain as a VST3) and a return track. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher;
    std::string track;
    std::string compressor;
    std::string gain;
    std::string returnTrack;

    explicit Fixture (vibe::AudioDeviceMode device = vibe::AudioDeviceMode::none)
        : testEngine (device)
        , dispatcher (testEngine.engine())
    {
        dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        const auto scanned = call (dispatcher, "plugins.scan",
                                   {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
        call (dispatcher, "project.new");
        track = createTrack ("audio");
        returnTrack = createTrack ("return");
        const auto wav = testEngine.tempDir().file ("sine.wav");
        REQUIRE (vibe::test::writeSineWav (wav, 3.0, 1000.0));
        call (dispatcher, "clip.importAudio",
              {{"trackId", track}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
        call (dispatcher, "send.add", {{"trackId", track}, {"returnTrackId", returnTrack}, {"levelDb", -6}});
        compressor = addEffect ("compressor");
        for (const auto& plugin : scanned.at ("plugins"))
            if (plugin.at ("name") == "VibeTestGain")
                gain = addEffect (plugin.at ("id").get<std::string>());
        REQUIRE_FALSE (gain.empty());
        pumpMessageLoop();
    }

    std::string createTrack (const std::string& kind)
    {
        return call (dispatcher, "track.create", {{"kind", kind}}).at ("track").at ("id").get<std::string>();
    }

    std::string addEffect (const std::string& pluginId)
    {
        return call (dispatcher, "device.addEffect", {{"trackId", track}, {"pluginId", pluginId}})
            .at ("device")
            .at ("id")
            .get<std::string>();
    }

    [[nodiscard]] std::vector<Target> targets() const
    {
        return {{track, "volume", -60.0, 6.0},
                {track, "pan", -1.0, 1.0},
                {track, "send:" + returnTrack, -60.0, 6.0},
                {"master", "volume", -60.0, 6.0},
                {track, "device:" + compressor + ":makeup"},
                {track, std::string ("device:") + gain + ":" + gainParameterId}};
    }

    void setPoints (const Target& target, const json& points)
    {
        call (dispatcher, "automation.setPoints",
              {{"trackId", target.trackId}, {"target", target.target}, {"points", points}});
    }

    /** The parameters that have automation points now. */
    std::vector<tracktion::AutomatableParameter::Ptr> automatedParameters()
    {
        std::vector<tracktion::AutomatableParameter::Ptr> result;
        for (auto* parameter : dispatcher.context().project()->edit().getAllAutomatableParams (true))
            if (parameter->getCurve().getNumPoints() > 0)
                result.emplace_back (parameter);
        return result;
    }
};

/** Evaluates a parameter's automation without a pause on its own thread, until it is destroyed. */
class Reader final
{
public:
    /** `wholePlugin`: as Tracktion does before a plugin processes a block; otherwise as the track fader does for the
        end of its block. The parameter must always have one of the two values. */
    Reader (tracktion::AutomatableParameter& parameter, bool wholePlugin, float valueA, float valueB)
        : thread (
              [this, &parameter, wholePlugin, valueA, valueB]
              {
                  auto& owner = parameter.automatableEditElement;
                  for (int i = 0; !stop.load(); ++i)
                  {
                      const auto time = tracktion::TimePosition::fromSeconds (0.001 * (i % 1000));
                      if (wholePlugin)
                          owner.updateParameterStreams (time);
                      else if (parameter.isAutomationActive())
                          parameter.updateFromAutomationSources (time);
                      const auto value = parameter.getCurrentValue();
                      if (std::abs (value - valueA) > 1.0e-4f && std::abs (value - valueB) > 1.0e-4f)
                          ++wrongValues;
                      ++rounds;
                  }
              })
    {
    }

    ~Reader()
    {
        stop = true;
        thread.join();
    }

    Reader (const Reader&) = delete;
    Reader& operator= (const Reader&) = delete;

    void waitForRounds (int count) const
    {
        const auto end = rounds.load() + count;
        while (rounds.load() < end)
            std::this_thread::yield();
    }

    std::atomic<int> wrongValues{0};

private:
    std::atomic<bool> stop{false};
    std::atomic<std::int64_t> rounds{0};
    std::thread thread; // last: it uses the members above
};

/** Counts the rounds against one reader: `most` of them, but after 3 s only until there are `fewest`. When other
    processes keep the processors busy, each wait for the reader can cost a time slice; all rounds would take minutes.
    Without the T-216 patch the crash came within 17 rounds in every run, usually in the first three. */
class RoundLimit final
{
public:
    RoundLimit (int fewestRounds, int mostRounds)
        : fewest (fewestRounds)
        , most (mostRounds)
    {
    }

    [[nodiscard]] bool allows (int round) const
    {
        return round < fewest || (round < most && std::chrono::steady_clock::now() < end);
    }

private:
    int fewest;
    int most;
    std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds (3);
};

/** Access to the protected list of a parameter's modifiers, which Tracktion creates on first use. */
struct ModifierListAccess final : tracktion::AutomatableParameter
{
    static bool exists (const tracktion::AutomatableParameter& parameter)
    {
        return (parameter.*(&ModifierListAccess::automationSourceList)) != nullptr;
    }
};
} // namespace

TEST_CASE ("T-216 AC1 the last automation points can be removed while the audio thread reads them",
           "[automation][realtime][vst3]")
{
    Fixture f;
    for (const auto& target : f.targets())
    {
        f.setPoints (target, json::array ({point (0, target.maximum), point (8, target.maximum)}));
        const auto automated = f.automatedParameters();
        REQUIRE (automated.size() == 1);
        auto& parameter = *automated.front();
        auto& curve = parameter.getCurve();
        const auto curveValue = curve.getPointValue (0);
        const auto explicitValue = parameter.getCurrentExplicitValue();
        INFO (target.target << ": curve " << curveValue << ", explicit " << explicitValue);
        REQUIRE (std::abs (curveValue - explicitValue) > 0.01f);

        // Outside the undo history, as a live gesture does: undo steps come from commands only.
        const std::vector<juce::ValueTree> points (curve.state.begin(), curve.state.end());
        const auto removePoints = [&]
        {
            curve.state.removeAllChildren (nullptr);
            parameter.updateStream();
        };
        const auto addPoints = [&]
        {
            for (const auto& entry : points)
                curve.state.appendChild (entry, nullptr);
            parameter.updateStream();
        };

        removePoints();
        for (const auto wholePlugin : {true, false})
        {
            int stuckValues = 0;
            Reader reader (parameter, wholePlugin, curveValue, explicitValue);
            const RoundLimit limit (50, 2000);
            for (int round = 0; limit.allows (round); ++round)
            {
                addPoints();
                reader.waitForRounds (1 + round % 3);
                removePoints();
                // From here on no automation sets the value again: it must be the explicit one. (The fader's own
                // evaluation is not covered by the plugin's lock; it reads its command value then.)
                if (wholePlugin && std::abs (parameter.getCurrentValue() - explicitValue) > 1.0e-4f)
                    ++stuckValues;
            }
            CHECK (reader.wrongValues.load() == 0);
            CHECK (stuckValues == 0);
        }
        addPoints(); // as the command left them
        call (f.dispatcher, "automation.removePoints", {{"trackId", target.trackId}, {"target", target.target}});
        pumpMessageLoop (20);
        REQUIRE (f.automatedParameters().empty());
    }
}

TEST_CASE ("T-230 AC1 commands, undo and redo never leave the audio thread a curve without points",
           "[automation][realtime][undo][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;
    for (const auto& target : f.targets())
    {
        const json lane{{"trackId", target.trackId}, {"target", target.target}};
        json points = lane;
        points["points"] = json::array ({point (0, target.maximum), point (8, target.maximum)});

        call (d, "automation.setPoints", points);
        const auto automated = f.automatedParameters();
        REQUIRE (automated.size() == 1);
        auto& parameter = *automated.front();
        const auto curveValue = parameter.getCurve().getPointValue (0);
        const auto explicitValue = parameter.getCurrentExplicitValue();
        INFO (target.target << ": curve " << curveValue << ", explicit " << explicitValue);
        REQUIRE (std::abs (curveValue - explicitValue) > 0.01f);
        call (d, "edit.undo");

        const auto undoOrRedo = [&] (std::string_view method) { REQUIRE (call (d, method).at ("applied") == true); };
        const json batch{{"commands", json::array ({{{"method", "automation.setPoints"}, {"params", points}}})}};

        for (const auto wholePlugin : {true, false})
        {
            Reader reader (parameter, wholePlugin, curveValue, explicitValue);
            const auto expectPoints = [&] (int count)
            {
                REQUIRE (parameter.getCurve().getNumPoints() == count);
                reader.waitForRounds (1);
            };
            const RoundLimit limit (5, 100); // each round removes the last points four times
            for (int round = 0; limit.allows (round); ++round)
            {
                call (d, "automation.setPoints", points);
                expectPoints (2);
                undoOrRedo ("edit.undo"); // the last points go
                expectPoints (0);
                undoOrRedo ("edit.redo");
                expectPoints (2);
                call (d, "automation.removePoints", lane);
                expectPoints (0);
                undoOrRedo ("edit.undo");
                expectPoints (2);
                undoOrRedo ("edit.undo");
                expectPoints (0);
                call (d, "edit.batch", batch);
                expectPoints (2);
                undoOrRedo ("edit.undo");
                expectPoints (0);
            }
            CHECK (reader.wrongValues.load() == 0);
        }
    }
}

TEST_CASE ("T-216 AC1 an opened project's automation needs nothing created on the audio thread",
           "[automation][project][vst3]")
{
    Fixture f;
    for (const auto& target : f.targets())
        f.setPoints (target, json::array ({point (0, target.minimum), point (8, target.maximum)}));
    const auto path = f.testEngine.tempDir().file ("Automated.vibe").getFullPathName().toStdString();
    call (f.dispatcher, "project.save", {{"path", path}});
    call (f.dispatcher, "project.new");
    call (f.dispatcher, "project.open", {{"path", path}});

    const auto automated = f.automatedParameters();
    REQUIRE (automated.size() == f.targets().size());
    for (const auto& parameter : automated)
    {
        INFO (parameter->getFullName());
        CHECK (ModifierListAccess::exists (*parameter));
    }
}

TEST_CASE ("T-216 AC2 random automation edits, undo and redo during playback", "[automation][realtime][undo][vst3]")
{
    const auto* requested = std::getenv ("VIBE_AUTOMATION_STRESS_SECONDS"); // NOLINT(concurrency-mt-unsafe)
    const auto seconds = requested != nullptr ? std::max (1, std::atoi (requested)) : 3;

    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (f.testEngine.engineHost().audioDeviceError().empty());
    auto& d = f.dispatcher;
    const auto targets = f.targets();
    call (d, "transport.setLoop", {{"start", 0.0}, {"length", 4.0}, {"enabled", true}});
    REQUIRE (call (d, "transport.play").at ("playing") == true);

    std::mt19937 random (216); // NOLINT(cert-msc32-c,cert-msc51-cpp): the same edits in every run
    const auto below = [&random] (int limit) { return static_cast<int> (random() % static_cast<unsigned> (limit)); };
    const auto setPointsParams = [&]
    {
        const auto& target = targets[static_cast<std::size_t> (below (static_cast<int> (targets.size())))];
        std::vector<int> steps;
        for (int i = 1 + below (6); --i >= 0;)
            steps.push_back (below (32));
        std::sort (steps.begin(), steps.end());
        steps.erase (std::unique (steps.begin(), steps.end()), steps.end());
        auto points = json::array();
        for (const auto step : steps)
            points.push_back (
                point (step / 8.0, target.minimum + (target.maximum - target.minimum) * (below (101) / 100.0)));
        return json{{"trackId", target.trackId}, {"target", target.target}, {"points", points}};
    };

    const auto isAutomationStep = [] (const juce::String& description)
    { return description.startsWith ("automation.") || description == "edit.batch"; };

    int edits = 0;
    int undos = 0;
    int redos = 0;
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds (seconds))
    {
        const auto action = below (10);
        if (action < 2)
        {
            call (d, "automation.setPoints", setPointsParams());
            ++edits;
        }
        else if (action == 2)
        {
            auto commands = json::array();
            for (int i = 0; i < 8; ++i)
                commands.push_back ({{"method", "automation.setPoints"}, {"params", setPointsParams()}});
            call (d, "edit.batch", {{"commands", commands}});
            ++edits;
        }
        else if (action == 3)
        {
            const auto& target = targets[static_cast<std::size_t> (below (static_cast<int> (targets.size())))];
            json params{{"trackId", target.trackId}, {"target", target.target}};
            if (call (d, "automation.get", params).at ("lane").at ("points").empty())
                continue;
            if (below (3) > 0)
                call (d, "automation.removePoints", params);
            else
            {
                params["enabled"] = below (2) == 0;
                call (d, "automation.setEnabled", params);
            }
            ++edits;
        }
        else
        {
            // Several steps at once, so that curves often lose their last point.
            const auto undo = action < 8;
            for (int i = 1 + below (4); --i >= 0;)
            {
                if (undo && !isAutomationStep (d.context().project()->undoManager().getUndoDescription()))
                    break; // the project's set-up is not undone
                if (call (d, undo ? "edit.undo" : "edit.redo").at ("applied") == true)
                    ++(undo ? undos : redos);
            }
        }
        if (below (4) == 0)
            pumpMessageLoop (1 + below (15)); // also past Tracktion's 10 ms timer for changed curves
    }

    CHECK (call (d, "transport.get").at ("playing") == true);
    call (d, "transport.stop");
    CHECK (edits > 0);
    CHECK (undos > 0);
    CHECK (redos > 0);
    if (requested != nullptr)
        std::cout << "T-216 stress: " << seconds << " s of playback, " << edits << " edits, " << undos << " undo and "
                  << redos << " redo steps\n";
}
