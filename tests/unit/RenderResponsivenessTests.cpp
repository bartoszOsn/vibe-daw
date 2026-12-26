// T-213: analyses, renders, exports, own reads during a batch, and stopping a recording.
// AC1: while one runs, stop, pause and reads are answered within 100 ms, and playback has no gap.
// AC2: edits meanwhile wait no longer than 200 ms; the result describes the project as it was at the start.
// AC4: a client reads what it wrote, also when it asks while its batch runs.
// AC5: a stop takes effect within 100 ms while the project records and another command runs; the take is kept.
//
// What must happen within a wall-clock time is tried up to three times: a loaded CI machine may delay the threads
// once, but without the change no attempt succeeds.

#include "../../cmake/patches/tracktion_RenderThreads.h"
#include "support/AudioFixtures.h"
#include "support/ResponsivenessRig.h"
#include "support/ScopedLogCapture.h"
#include "support/TestEngine.h"
#include "support/WaitingJobs.h"
#include "vibe/FolderDeleter.h"
#include "vibe/analysis/AudioExport.h"
#include "vibe/commands/BackgroundJobs.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Transport.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

using nlohmann::json;
using vibe::commands::BackgroundJobs;
using vibe::commands::CommandResult;
using vibe::test::Clock;
using vibe::test::entry;
using vibe::test::Rig;
using vibe::test::step;
using vibe::test::worstBreak;

namespace
{
double millisecondsBetween (Clock::time_point from, Clock::time_point to)
{
    return std::chrono::duration<double, std::milli> (to - from).count();
}

/** A long command with a path for its result if it writes one. */
struct LongWork
{
    std::string method;
    json params;
};

/** 40 s of the song: a second or more of work, also on a fast machine. (A Windows debug build with four tests at once
    needs about 200 ms for each second of the song.) */
LongWork longWork (const Rig& rig, const std::string& method)
{
    json params{{"start", 0.0}, {"end", 80.0}};
    if (method == "project.render" || method == "export.audio")
        params["path"] = rig.files.file ("mix.wav").getFullPathName().toStdString();
    if (method == "export.audio")
        params["format"] = "wav";
    if (method == "analysis.analyze")
        params["spectrogram"] = json::object();
    return {method, params};
}

/** Tracks with instruments and effects, so that a render takes a while. */
void addTracks (Rig& rig, int count)
{
    auto commands = json::array();
    for (int i = 0; i < count; ++i)
    {
        const auto track = rig.track ("midi");
        const auto clip = rig.midiClip (track, 0.0);
        auto notes = json::array();
        for (int n = 0; n < 8; ++n)
            notes.push_back ({{"pitch", 48 + n + i % 12}, {"start", n * 0.5}, {"length", 0.5}, {"velocity", 20}});
        commands.push_back (entry ("notes.add", {{"clipId", clip}, {"notes", notes}}));
        commands.push_back (entry ("mixer.setVolume", {{"trackId", track}, {"volumeDb", -60.0}}));
    }
    rig.run ("edit.batch", {{"commands", commands}});
}

/** The user sends one request after the other, each when the one before is answered. */
struct Prober
{
    Prober (Rig& rigToUse, std::vector<std::pair<std::string, json>> requests)
        : rig (rigToUse)
        , list (std::move (requests))
    {
    }

    void poll()
    {
        if (sent)
        {
            const auto response = rig.user->response (id);
            if (!response)
                return;
            CHECK (response->content.contains ("result"));
            const auto took = millisecondsBetween (*sent, response->time);
            if (took > longest)
            {
                longest = took;
                slowest = list[index % list.size()].first;
            }
            ++answers;
            ++index;
            sent.reset();
        }
        ++id;
        sent = Clock::now();
        rig.user->send (id, list[index % list.size()].first, list[index % list.size()].second);
    }

    Rig& rig;
    std::vector<std::pair<std::string, json>> list;
    std::size_t index = 0;
    int id = 10000;
    int answers = 0;
    double longest = 0.0;
    std::string slowest;
    std::optional<Clock::time_point> sent;
};

/** The first channel. (The files differ in the time of day they contain.) */
std::vector<float> samplesOf (const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> audio (1, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&audio, 0, audio.getNumSamples(), 0, true, false));
    return {audio.getReadPointer (0), audio.getReadPointer (0) + audio.getNumSamples()};
}

bool isUnfinished (Rig& rig)
{
    return rig.dispatcher.backgroundJobs().size() > 0;
}
} // namespace

TEST_CASE ("T-213 AC1 reads are answered within 100 ms during an analysis, a render and an export, without a gap",
           "[analysis][render][rpc][testdevices]")
{
    const std::string method = GENERATE ("analysis.analyze", "project.render", "export.audio");
    INFO (method);
    Rig rig;
    rig.addSine();
    addTracks (rig, 8);

    double longest = 1.0e9;
    for (int attempt = 1; attempt <= 3 && longest > 100.0; ++attempt)
    {
        rig.play();
        rig.listener.kept = 0;
        rig.listener.keeping = true;
        const auto work = longWork (rig, method);
        const int id = attempt;
        rig.agent->send (id, work.method, work.params);
        Prober prober (rig, {{"transport.get", json::object()},
                             {"project.get", json::object()},
                             {"mixer.getMeters", json::object()},
                             {"edit.getHistory", json::object()}});
        REQUIRE (rig.pumpUntil (
            [&]
            {
                prober.poll();
                return rig.agent->response (id).has_value();
            }));
        rig.listener.keeping = false;
        vibe::test::pumpMessageLoop (20);
        INFO (rig.agent->response (id)->content.dump().substr (0, 500));
        REQUIRE (rig.agent->response (id)->content.contains ("result"));
        longest = prober.longest;
        INFO ("attempt " << attempt << ": " << prober.answers << " answers, the slowest (" << prober.slowest
                         << ") after " << prober.longest << " ms");
        CHECK (prober.answers > 20);
        CHECK (rig.playing());
        CHECK (rig.listener.kept.load() > 24000);
        CHECK (worstBreak (rig.listener) < 0.001);
        rig.run ("transport.stop");
        if (longest > 100.0)
            WARN (method << ": the slowest answer (" << prober.slowest << ") took " << longest << " ms");
    }
    CHECK (longest <= 100.0);
}

TEST_CASE ("T-213 AC1 stop and pause are answered within 100 ms during an analysis, a render and an export",
           "[analysis][render][rpc][transport][testdevices]")
{
    const std::string method = GENERATE ("analysis.analyze", "project.render", "export.audio");
    const std::string stop = GENERATE ("transport.stop", "transport.pause");
    INFO (method << ", " << stop);
    Rig rig;
    rig.addSine();
    addTracks (rig, 8);

    double took = 1.0e9;
    double sound = 1.0e9;
    for (int attempt = 1; attempt <= 3 && (took > 100.0 || sound > 100.0); ++attempt)
    {
        rig.play();
        const auto work = longWork (rig, method);
        rig.agent->send (attempt, work.method, work.params);
        REQUIRE (rig.pumpUntil ([&] { return isUnfinished (rig); }));
        vibe::test::pumpMessageLoop (100);
        REQUIRE_FALSE (rig.agent->response (attempt).has_value());

        const auto sent = Clock::now();
        const auto heard = rig.listener.loudMilliseconds();
        rig.user->send (50 + attempt, stop);
        REQUIRE (rig.pumpUntil ([&] { return rig.user->response (50 + attempt).has_value(); }));
        took = millisecondsBetween (sent, rig.user->response (50 + attempt)->time);
        CHECK_FALSE (rig.agent->response (attempt).has_value()); // it goes on
        vibe::test::pumpMessageLoop (150);
        sound = rig.listener.loudMilliseconds() - heard;
        CHECK_FALSE (rig.playing());
        REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (attempt).has_value(); }));
        CHECK (rig.agent->response (attempt)->content.contains ("result"));
    }
    CHECK (took <= 100.0);
    CHECK (sound <= 100.0);
}

TEST_CASE ("T-213 AC2 edits during an analysis wait at most 200 ms and are not in its result",
           "[analysis][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    addTracks (rig, 4);
    const auto expected = rig.run ("analysis.analyze", {{"start", 0.0}, {"end", 60.0}});
    const auto tracks = rig.run ("project.get").at ("tracks");
    const auto sine = tracks.front().at ("id").get<std::string>();

    double longest = 1.0e9;
    for (int attempt = 1; attempt <= 3 && longest > 200.0; ++attempt)
    {
        rig.agent->send (attempt, "analysis.analyze", {{"start", 0.0}, {"end", 60.0}});
        REQUIRE (rig.pumpUntil ([&] { return isUnfinished (rig); }));
        Prober prober (rig, {{"mixer.setVolume", {{"trackId", sine}, {"volumeDb", -20.0}}},
                             {"track.create", {{"kind", "midi"}}},
                             {"transport.setTempo", {{"tempoBpm", 97.0}}},
                             {"edit.undo", json::object()},
                             {"edit.undo", json::object()},
                             {"edit.undo", json::object()}});
        REQUIRE (rig.pumpUntil (
            [&]
            {
                prober.poll();
                return rig.agent->response (attempt).has_value();
            }));
        REQUIRE (rig.pumpUntil ([&] { return rig.user->response (prober.id).has_value(); }));
        while (prober.index % 6 != 5) // put back what the last round changed
        {
            prober.poll();
            REQUIRE (rig.pumpUntil ([&] { return rig.user->response (prober.id).has_value(); }));
        }
        CHECK (prober.answers >= 6);
        longest = prober.longest;
        INFO ("attempt " << attempt << ": the slowest edit (" << prober.slowest << ") took " << longest << " ms");
        CHECK (rig.agent->response (attempt)->content.at ("result") == expected);
        if (longest > 200.0)
            WARN ("the slowest edit (" << prober.slowest << ") took " << longest << " ms");
    }
    CHECK (longest <= 200.0);
}

TEST_CASE ("T-213 AC2 an analysis gets on beside a client that never stops asking", "[analysis][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    // Three commands are always under way, so the server never runs out of requests.
    const auto until = Clock::now() + std::chrono::seconds (8);
    rig.user->setOnMessage (
        [&] (const auto& message)
        {
            if (message.content.contains ("id") && Clock::now() < until)
                rig.user->send (message.content.at ("id").template get<int>() + 3, "test.step", {{"milliseconds", 5}});
        });
    for (int id = 1; id <= 3; ++id)
        rig.user->send (id, "test.step", {{"milliseconds", 5}});
    rig.agent->send (1, "analysis.analyze", {{"start", 0.0}, {"end", 2.0}});
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (1).has_value() && Clock::now() > until; }));
    rig.user->setOnMessage ({});
    CHECK (rig.agent->response (1)->content.contains ("result"));
    CHECK (rig.agent->response (1)->time < until);
}

TEST_CASE ("T-213 AC2 a render has the project of its start, also when that is closed meanwhile",
           "[render][rpc][testdevices]")
{
    Rig rig;
    rig.addSine(); // in the audio folder of an unsaved project, which goes with it
    addTracks (rig, 4);
    const auto before = rig.files.file ("before.wav");
    const auto during = rig.files.file ("during.wav");
    const auto path = [] (const juce::File& file) { return file.getFullPathName().toStdString(); };
    rig.run ("project.render", {{"path", path (before)}, {"start", 0.0}, {"end", 40.0}});

    rig.agent->send (1, "project.render", {{"path", path (during)}, {"start", 0.0}, {"end", 40.0}});
    REQUIRE (rig.pumpUntil ([&] { return isUnfinished (rig); }));
    rig.user->send (2, "project.new");
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (2).has_value(); }));
    CHECK (rig.user->response (2)->content.contains ("result"));
    CHECK (isUnfinished (rig));
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (1).has_value(); }));
    INFO (rig.agent->response (1)->content.dump());
    REQUIRE (rig.agent->response (1)->content.contains ("result"));
    const auto expected = samplesOf (before);
    CHECK (std::any_of (expected.begin(), expected.end(), [] (float sample) { return std::abs (sample) > 0.1f; }));
    const bool same = expected == samplesOf (during);
    CHECK (same);
}

TEST_CASE (
    "T-215 AC1 the temporary folder of a closed project goes when the last render that reads it ends or is given up",
    "[render][engine]")
{
    const std::string end = GENERATE ("the render ends", "quitting while it runs", "quitting while it waits");
    INFO (end);
    vibe::test::TempDir dir;
    juce::File staging;
    juce::File newStaging;
    std::atomic<int> deletions{0}; // outlives the engine, whose thread counts
    std::atomic<bool> onMessageThread{false};
    {
        vibe::test::TestEngine testEngine;
        vibe::commands::CommandDispatcher dispatcher (testEngine.engine());
        const auto call = [&] (const std::string& method, const json& params = json::object())
        {
            const auto result = dispatcher.dispatch (method, params);
            INFO (method << " -> " << result.toJson().dump());
            REQUIRE (result.ok());
            return result.value();
        };
        const auto path = [&] (const char* name) { return dir.file (name).getFullPathName().toStdString(); };
        REQUIRE (vibe::test::writeSineWav (dir.file ("sine.wav"), 2.0, 440.0));
        call ("project.new");
        const auto track = call ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
        call ("clip.importAudio", {{"trackId", track}, {"filePath", path ("sine.wav")}, {"start", 0.0}});
        staging = dispatcher.context().project()->stagingRoot();
        REQUIRE (staging.isDirectory());
        auto* deleter = vibe::folderDeleter (testEngine.engine());
        REQUIRE (deleter != nullptr);
        deleter->setHookForTests (
            [&, messageThread = std::this_thread::get_id()]
            {
                ++deletions;
                if (std::this_thread::get_id() == messageThread)
                    onMessageThread = true;
            });

        std::optional<vibe::test::WaitingJobs> before;
        if (end != "quitting while it runs")
            before.emplace (dispatcher.backgroundJobs(), 1);
        // Half an hour of the song when quitting, so that the render cannot be over by then.
        const double beats = end == "the render ends" ? 4.0 : 3600.0;
        std::optional<CommandResult> result;
        REQUIRE_FALSE (dispatcher
                           .dispatchInBackground ("project.render",
                                                  {{"path", path ("mix.wav")}, {"start", 0.0}, {"end", beats}},
                                                  vibe::commands::AccessLevel::full, 0,
                                                  [&] (CommandResult value) { result = std::move (value); })
                           .has_value());
        call ("project.new"); // closes the project, the render keeps its files
        vibe::test::pumpMessageLoop (200);
        REQUIRE_FALSE (result.has_value());
        newStaging = dispatcher.context().project()->stagingRoot(); // project.new has made it for its answer
        CHECK (newStaging != staging);
        CHECK (newStaging.isDirectory());
        CHECK (staging.isDirectory());
        CHECK (deletions == 0);

        if (end == "the render ends")
        {
            before->release();
            REQUIRE (Rig::pumpUntil ([&] { return result.has_value(); }));
            INFO (result->toJson().dump());
            CHECK (result->ok());
            CHECK (Rig::pumpUntil ([&] { return !staging.exists(); })); // while the engine goes on
            CHECK (deletions == 1);
            CHECK (newStaging.isDirectory());
        }
    }
    CHECK_FALSE (staging.exists());
    CHECK_FALSE (newStaging.exists());
    CHECK (deletions == 2);
    CHECK_FALSE (onMessageThread);
}

TEST_CASE ("T-213 AC2 several analyses at once each have the project of their start, in order",
           "[analysis][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    const auto sine = rig.run ("project.get").at ("tracks").front().at ("id").get<std::string>();
    // More than may be started at once.
    const int count = static_cast<int> (BackgroundJobs::maxJobs) + 3;
    for (int i = 0; i < count; ++i)
    {
        rig.agent->send (100 + i, "mixer.setVolume", {{"trackId", sine}, {"volumeDb", -2.0 * i}});
        rig.agent->send (i + 1, "analysis.analyze", {{"start", 0.0}, {"end", 8.0}});
    }
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (count).has_value(); }));
    std::optional<Clock::time_point> last;
    std::optional<double> loudest;
    for (int i = 0; i < count; ++i)
    {
        const auto response = rig.agent->response (i + 1);
        REQUIRE (response.has_value());
        INFO (response->content.dump().substr (0, 500));
        REQUIRE (response->content.contains ("result"));
        const double peak = response->content.at ("result").at ("levels").at ("samplePeakDb");
        if (!loudest)
            loudest = peak;
        CHECK (peak == Catch::Approx (*loudest - 2.0 * i).margin (0.02));
        CHECK ((!last || *last <= response->time));
        last = response->time;
    }
}

TEST_CASE ("T-213 AC1 a command that names the file of a render waits for it, others do not",
           "[render][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    addTracks (rig, 4);
    const auto target = rig.track ("audio");
    const auto path = rig.files.file ("bounce.wav").getFullPathName().toStdString();
    rig.agent->send (1, "project.render", {{"path", path}, {"start", 0.0}, {"end", 60.0}});
    rig.agent->send (2, "transport.get");
    rig.agent->send (3, "clip.importAudio", {{"trackId", target}, {"filePath", path}, {"start", 0.0}});
    rig.agent->send (4, "project.get");
    REQUIRE (rig.pumpUntil ([&] { return isUnfinished (rig); }));
    rig.user->send (5, "project.get");
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (4).has_value(); }));
    const auto messages = rig.agent->messages();
    std::vector<int> order;
    for (const auto& message : messages)
        if (message.content.contains ("id"))
            order.push_back (message.content.at ("id").get<int>());
    CHECK (order == std::vector<int> ({2, 1, 3, 4}));
    CHECK (rig.agent->response (3)->content.contains ("result"));
    CHECK (rig.user->response (5)->time < rig.agent->response (1)->time);
}

TEST_CASE ("T-213 AC1 the analysis of a client that is gone and the render of an engine that quits are given up",
           "[render][rpc][testdevices]")
{
    const bool quits = GENERATE (false, true);
    INFO ((quits ? "the engine quits" : "the client is gone"));
    Rig rig;
    rig.addSine();
    addTracks (rig, 8);
    const auto folder = rig.files.path().getChildFile ("renders");
    REQUIRE (folder.createDirectory().wasOk());
    if (quits)
        rig.agent->send (1, "project.render",
                         {{"path", folder.getChildFile ("mix.wav").getFullPathName().toStdString()},
                          {"start", 0.0},
                          {"end", 2000.0}});
    else
        rig.agent->send (1, "analysis.analyze", {{"start", 0.0}, {"end", 600.0}});
    REQUIRE (rig.pumpUntil ([&] { return isUnfinished (rig); }));
    vibe::test::pumpMessageLoop (300);
    REQUIRE (isUnfinished (rig));

    const auto start = Clock::now();
    if (quits)
        rig.server.stop();
    else
    {
        rig.agent.reset();
        REQUIRE (rig.pumpUntil ([&] { return !isUnfinished (rig); }));
    }
    CHECK_FALSE (isUnfinished (rig));
    CHECK (millisecondsBetween (start, Clock::now()) < 3000.0);
    CHECK (folder.getNumberOfChildFiles (juce::File::findFilesAndDirectories) == 0);
    rig.run ("transport.get"); // still in order
}

TEST_CASE ("T-213 AC1 quitting while an export is encoded does not wait for the end of it",
           "[export][mp3][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    const auto folder = rig.files.path().getChildFile ("exports");
    REQUIRE (folder.createDirectory().wasOk());
    rig.agent->send (1, "export.audio",
                     {{"path", folder.getChildFile ("mix.mp3").getFullPathName().toStdString()},
                      {"format", "mp3"},
                      {"start", 0.0},
                      {"end", 600.0}});
    // The encoder creates its file when it begins.
    REQUIRE (rig.pumpUntil ([&] { return folder.getNumberOfChildFiles (juce::File::findFiles, "*.mp3") > 0; }));
    REQUIRE (isUnfinished (rig));

    const auto start = Clock::now();
    rig.server.stop();
    const auto took = millisecondsBetween (start, Clock::now());
    INFO ("stopped after " << took << " ms");
    CHECK (took < 1000.0);
    CHECK_FALSE (isUnfinished (rig));
    CHECK (folder.getNumberOfChildFiles (juce::File::findFilesAndDirectories) == 0);
}

TEST_CASE ("T-213 AC1 encoding ends when its task is given up", "[export][mp3]")
{
    const vibe::test::TempDir dir;
    const auto source = dir.file ("source.wav");
    REQUIRE (vibe::test::writeSineWav (source, 2.0, 440.0));
    std::atomic<bool> cancelled{false};
    const vibe::TaskControl control (cancelled);
    CHECK (vibe::encodeWav (source, dir.file ("whole.wav"), {}, &control).ok);
    CHECK (vibe::encodeMp3 (source, dir.file ("whole.mp3"), {}, &control).ok);
    cancelled = true;
    CHECK_THROWS_AS (vibe::encodeWav (source, dir.file ("part.wav"), {}, &control), vibe::TaskCancelled);
    CHECK_THROWS_AS (vibe::encodeMp3 (source, dir.file ("part.mp3"), {}, &control), vibe::TaskCancelled);
}

TEST_CASE ("T-213 AC1 stop and reads pass a request of the same client that waits for the file of a render",
           "[render][rpc][transport][testdevices]")
{
    const bool duringBatch = GENERATE (false, true);
    INFO ((duringBatch ? "while another client's batch runs" : "between commands"));
    Rig rig;
    rig.addSine();
    addTracks (rig, 4);
    const auto target = rig.track ("audio");
    const auto path = rig.files.file ("bounce.wav").getFullPathName().toStdString();
    rig.play();
    rig.agent->send (1, "project.render", {{"path", path}, {"start", 0.0}, {"end", 80.0}});
    rig.agent->send (2, "clip.importAudio", {{"trackId", target}, {"filePath", path}, {"start", 0.0}});
    REQUIRE (rig.pumpUntil ([&] { return isUnfinished (rig); }));
    vibe::test::pumpMessageLoop (50); // the import waits now

    double heard = 0.0;
    const auto ask = [&]
    {
        rig.agent->send (3, "transport.get");
        rig.agent->send (4, "mixer.getMeters");
        rig.agent->send (5, "project.get"); // depends on the import (AC4)
        heard = rig.listener.loudMilliseconds();
        rig.agent->send (6, "transport.stop");
        rig.agent->send (7, "transport.get");
    };
    if (duringBatch)
    {
        rig.onStep = [&] (int index)
        {
            if (index == 1)
                ask();
        };
        auto commands = json::array();
        for (int i = 0; i < 20; ++i)
            commands.push_back (step (20));
        rig.user->send (1, "edit.batch", {{"commands", commands}});
    }
    else
        ask();
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (6) && rig.agent->response (7); }));
    vibe::test::pumpMessageLoop (100);
    CHECK (rig.listener.loudMilliseconds() - heard <= 200.0);
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (5).has_value(); }));

    const auto time = [&] (int id) { return rig.agent->response (id)->time; };
    for (const int id : {3, 4, 6, 7})
    {
        INFO ("request " << id);
        REQUIRE (rig.agent->response (id).has_value());
        CHECK (rig.agent->response (id)->content.contains ("result"));
        CHECK (time (id) < time (1));
        if (duringBatch)
            CHECK (time (id) < rig.user->response (1)->time);
    }
    CHECK_FALSE (rig.agent->response (7)->content.at ("result").at ("playing").get<bool>());
    CHECK_FALSE (rig.playing());
    CHECK (time (1) < time (2));
    CHECK (time (2) < time (5));
    INFO (rig.agent->response (2)->content.dump());
    CHECK (rig.agent->response (2)->content.contains ("result"));
    bool imported = false;
    const json tracks = rig.agent->response (5)->content.at ("result").at ("tracks");
    for (const auto& track : tracks)
        imported = imported || (track.at ("id") == target && track.at ("clips").size() == 1U);
    CHECK (imported);
}

TEST_CASE ("T-213 AC1 a stop that passes a waiting request to play still wins", "[render][rpc][transport][testdevices]")
{
    Rig rig;
    rig.addSine();
    addTracks (rig, 4);
    const auto target = rig.track ("audio");
    const auto path = rig.files.file ("bounce.wav").getFullPathName().toStdString();
    rig.play();
    rig.agent->send (1, "project.render", {{"path", path}, {"start", 0.0}, {"end", 60.0}});
    rig.agent->send (2, "clip.importAudio", {{"trackId", target}, {"filePath", path}, {"start", 0.0}});
    rig.agent->send (3, "transport.play");
    rig.agent->send (4, "transport.stop");
    rig.agent->send (5, "track.create", {{"kind", "midi"}});
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (4).has_value(); }));
    CHECK_FALSE (rig.agent->response (1).has_value());
    CHECK_FALSE (rig.playing());
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (5).has_value(); }));
    CHECK (rig.agent->response (3)->content.contains ("result"));
    vibe::test::pumpMessageLoop (100);
    CHECK_FALSE (rig.playing());
    int answers = 0;
    for (const auto& message : rig.agent->messages())
        answers += message.content.contains ("id") && message.content.at ("id") == 4 ? 1 : 0;
    CHECK (answers == 1);
}

TEST_CASE ("T-213 AC1 reads pass an analysis that waits because there are too many", "[analysis][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    // The job in front of them ends when the test says so. With it there is one more than there are places.
    vibe::test::WaitingJobs first (rig.dispatcher.backgroundJobs(), 1);
    const int count = static_cast<int> (BackgroundJobs::maxJobs);
    for (int id = 1; id <= count; ++id)
        rig.agent->send (id, "analysis.analyze", {{"start", 0.0}, {"end", 1.0}});
    // While an analysis is being started, reads are answered between the steps of its copy, too: that is another case.
    // Once all places are taken, the last analysis waits, or will before the read behind it in the queue has its turn.
    REQUIRE (rig.pumpUntil ([&] { return rig.dispatcher.backgroundJobs().isFull(); }));
    rig.agent->send (50, "project.get");
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (50).has_value(); }));
    CHECK (rig.agent->response (50)->content.contains ("result"));
    CHECK (rig.dispatcher.backgroundJobs().size() == BackgroundJobs::maxJobs);
    for (int id = 1; id <= count; ++id)
        CHECK_FALSE (rig.agent->response (id).has_value());
    first.release();
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (count).has_value(); }));
    for (int id = 1; id <= count; ++id)
    {
        INFO ("request " << id);
        REQUIRE (rig.agent->response (id).has_value());
        CHECK (rig.agent->response (id)->content.contains ("result"));
    }
}

// No other test runs beside it, see tests/cmake/AloneTests.cmake.
TEST_CASE ("T-213 AC1 an analysis gets on beside programs that keep every processor busy",
           "[analysis][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    std::atomic<bool> busy{true};
    std::vector<std::thread> others;
    const juce::ScopeGuard join{[&]
                                {
                                    busy = false;
                                    for (auto& thread : others)
                                        thread.join();
                                }};
    for (int i = 0; i < juce::SystemStats::getNumCpus(); ++i)
        others.emplace_back (
            [&busy]
            {
                while (busy.load())
                {
                }
            });
    rig.agent->send (1, "analysis.analyze", {{"start", 0.0}, {"end", 16.0}});
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (1).has_value(); }, std::chrono::seconds (30)));
    CHECK (rig.agent->response (1)->content.contains ("result"));
}

TEST_CASE ("T-213 AC1 a fault in the long part of a command is in the log, a cancelled one is not",
           "[analysis][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    const vibe::test::ScopedLogCapture log;
    // The analysis waits behind a render; meanwhile its folder becomes a file.
    rig.user->send (
        1, "project.render",
        {{"path", rig.files.file ("mix.wav").getFullPathName().toStdString()}, {"start", 0.0}, {"end", 30.0}});
    REQUIRE (rig.pumpUntil ([&] { return isUnfinished (rig); }));
    rig.agent->send (1, "analysis.analyze", {{"start", 0.0}, {"end", 1.0}});
    REQUIRE (rig.pumpUntil ([&] { return rig.dispatcher.backgroundJobs().size() == 2; }));
    const auto folder = rig.dispatcher.context().analysisOutputs().folder();
    REQUIRE (folder.deleteRecursively());
    REQUIRE (folder.replaceWithText ("not a folder"));
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (1).has_value(); }));
    INFO (rig.agent->response (1)->content.dump());
    CHECK (rig.agent->response (1)->content.contains ("error"));
    CHECK (log.linesWith ("Vibe DAW: analysis.analyze: ").size() == 1U);
    CHECK (log.linesWith ("Vibe DAW: project.render").empty());
    CHECK (folder.deleteFile());

    rig.agent->send (2, "analysis.analyze", {{"start", 0.0}, {"end", 300.0}});
    REQUIRE (rig.pumpUntil ([&] { return isUnfinished (rig); }));
    rig.agent.reset();
    REQUIRE (rig.pumpUntil ([&] { return !isUnfinished (rig); }));
    CHECK (log.linesWith ("Vibe DAW: analysis.analyze: ").size() == 1U);
}

TEST_CASE ("T-213 AC4 a client that asks during its own batch gets the state after it",
           "[commands][batch][rpc][testdevices]")
{
    const bool whileRunning = GENERATE (false, true);
    INFO ((whileRunning ? "asked while the batch runs" : "asked right after sending the batch"));
    Rig rig;
    const auto clip = rig.midiClip (rig.track ("midi"));
    const auto tracksBefore = rig.run ("project.get").at ("tracks").size();

    const auto ask = [&]
    {
        rig.agent->send (10, "project.get");
        rig.agent->send (11, "notes.list", {{"clipId", clip}});
        rig.agent->send (12, "transport.get");
        rig.agent->send (13, "edit.getHistory");
        rig.agent->send (14, "mixer.getMeters");
    };
    rig.onStep = [&] (int index)
    {
        if (index != 5)
            return;
        rig.user->send (20, "project.get");
        rig.user->send (21, "transport.get");
        if (whileRunning)
            ask();
    };
    auto commands = json::array (
        {entry ("track.create", {{"kind", "midi"}}), entry ("transport.setTempo", {{"tempoBpm", 88.0}}),
         entry ("notes.add",
                {{"clipId", clip},
                 {"notes", json::array ({json{{"pitch", 60}, {"start", 0.0}, {"length", 1.0}, {"velocity", 90}}})}})});
    for (int i = 0; i < 30; ++i)
        commands.push_back (step (25));
    commands.push_back (entry ("track.create", {{"kind", "midi"}}));
    rig.sendBatch (commands);
    if (!whileRunning)
        ask();
    REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (13) && rig.agent->response (14); }));

    const auto batch = rig.agent->response (1);
    REQUIRE (batch.has_value());
    CHECK (batch->content.contains ("result"));
    const auto result = [&] (int id) { return rig.agent->response (id)->content.at ("result"); };
    CHECK (result (10).at ("tracks").size() == tracksBefore + 2);
    CHECK (result (11).at ("notes").size() == 1U);
    CHECK (result (12).at ("tempoBpm") == 88.0);
    CHECK (result (13).at ("undoDescription") == "Agent's batch");
    // Others are served meanwhile.
    REQUIRE (rig.user->response (20).has_value());
    CHECK (rig.user->response (20)->time < batch->time);
    CHECK (rig.user->response (20)->content.at ("result").at ("tracks").size() == tracksBefore);
    CHECK (rig.user->response (21)->time < batch->time);
}

namespace
{
std::string armedTrack (Rig& rig)
{
    const auto track = rig.track ("audio");
    rig.run ("track.setInput", {{"trackId", track}, {"audioChannels", json::array ({"Test In 1"})}});
    rig.run ("track.setMonitor", {{"trackId", track}, {"monitor", "off"}});
    rig.run ("track.setArmed", {{"trackId", track}, {"armed", true}});
    return track;
}

json clipsOf (const json& project, const std::string& trackId)
{
    for (const auto& track : project.at ("tracks"))
        if (track.at ("id") == trackId)
            return track.at ("clips");
    return {};
}
} // namespace

TEST_CASE ("T-213 AC5 a stop ends a recording within 100 ms while another command runs, and the take is kept",
           "[commands][batch][rpc][recording][testdevices]")
{
    const std::string stop = GENERATE ("transport.stop", "transport.pause");
    INFO (stop);
    Rig rig;
    rig.addSine(); // heard during the recording
    const auto clip = rig.midiClip (rig.track ("midi"));
    const auto recorded = armedTrack (rig);

    double sound = 1.0e9;
    for (int attempt = 1; attempt <= 3 && sound > 100.0; ++attempt)
    {
        rig.run ("transport.setPosition", {{"position", 0.0}});
        rig.run ("transport.record");
        REQUIRE (rig.pumpUntil ([&] { return rig.position() > 1.0; }));
        const auto undoBefore = rig.undoSteps();

        double heard = 0.0;
        double heardUntil = 0.0;
        double positionAtStop = 0.0;
        rig.onStep = [&] (int index)
        {
            if (index == 1)
            {
                heard = rig.listener.loudMilliseconds();
                positionAtStop = vibe::model::playheadTime (rig.dispatcher.context().project()->edit()).inSeconds();
                rig.user->send (attempt * 10, stop);
            }
            if (index == 2)
            {
                heardUntil = rig.listener.loudMilliseconds();
                rig.user->send (attempt * 10 + 1, "transport.get");
                rig.user->send (attempt * 10 + 2, "project.get");
            }
        };
        rig.sendBatch (
            json::array ({step (600), step (300),
                          entry ("notes.add",
                                 {{"clipId", clip},
                                  {"notes", json::array ({json{
                                                {"pitch", 60}, {"start", 0.0}, {"length", 1.0}, {"velocity", 90}}})}}),
                          step (100)}),
            attempt);
        CHECK (rig.batchResponse (attempt).contains ("result"));
        REQUIRE (rig.pumpUntil ([&] { return rig.user->response (attempt * 10).has_value(); }));
        rig.onStep = {};
        sound = heardUntil - heard;
        CHECK (rig.user->response (attempt * 10)->content.contains ("result"));
        CHECK_FALSE (rig.playing());

        // Clients see that it stopped, but not that the recording is over: its clip is not there yet.
        const auto state = rig.user->response (attempt * 10 + 1);
        REQUIRE (state.has_value());
        CHECK (state->time < rig.agent->response (attempt)->time);
        if (sound <= 100.0)
        {
            CHECK_FALSE (state->content.at ("result").at ("playing").get<bool>());
            CHECK (state->content.at ("result").at ("recording").at ("active").get<bool>());
            const auto meanwhile = rig.user->response (attempt * 10 + 2);
            REQUIRE (meanwhile.has_value());
            CHECK (clipsOf (meanwhile->content.at ("result"), recorded).empty());
        }
        CHECK_FALSE (rig.run ("transport.get").at ("recording").at ("active").get<bool>());

        // The take: a step of its own on top of the batch, as long as was recorded until the stop.
        CHECK (rig.undoSteps() == undoBefore + 2);
        const auto take = clipsOf (rig.run ("project.get"), recorded);
        INFO (take.dump());
        REQUIRE (take.size() == 1U);
        const double seconds = take.front().at ("length").get<double>() * 0.5; // 120 BPM
        if (sound <= 100.0)
        {
            CHECK (seconds > positionAtStop - 0.05);
            CHECK (seconds < positionAtStop + 0.15);
        }
        rig.run ("edit.undo");
        rig.run ("edit.undo");
    }
    CHECK (sound <= 100.0);
}

TEST_CASE ("T-213 AC5 a recording is over for clients only when its take is in the project",
           "[commands][batch][rpc][recording][testdevices]")
{
    Rig rig;
    const auto recorded = armedTrack (rig);
    rig.run ("transport.record");
    REQUIRE (rig.pumpUntil ([&] { return rig.position() > 0.5; }));

    SECTION ("while the file of the take is hashed")
    {
        auto& project = *rig.dispatcher.context().project();
        int calls = 0;
        project.recorder().finishTake (
            [&] (const std::function<void()>& work)
            {
                ++calls;
                CHECK (project.recorder().state().active);
                CHECK (clipsOf (project.snapshot(), recorded).empty());
                CHECK_FALSE (vibe::model::isActuallyPlaying (project.edit()));
                work();
            });
        CHECK (calls == 1);
        CHECK_FALSE (project.recorder().state().active);
        CHECK (clipsOf (project.snapshot(), recorded).size() == 1U);
    }

    SECTION ("for those who read during the rest of the command that ended it")
    {
        rig.onStep = [&] (int index)
        {
            if (index != 1)
                return;
            rig.user->send (1, "transport.get");
            rig.user->send (2, "project.get");
        };
        rig.sendBatch (
            json::array ({step (200), step (200), step (200), entry ("track.delete", {{"trackId", recorded}})}));
        CHECK (rig.batchResponse().contains ("result"));
        const auto state = rig.user->response (1);
        const auto project = rig.user->response (2);
        REQUIRE (state.has_value());
        REQUIRE (project.has_value());
        CHECK (project->time < rig.agent->response (1)->time);
        CHECK_FALSE (state->content.at ("result").at ("recording").at ("active").get<bool>());
        CHECK (clipsOf (project->content.at ("result"), recorded).size() == 1U);
    }
}

TEST_CASE ("T-213 AC5 a recorded file is read by the thread that the caller gives", "[recording][audio]")
{
    vibe::test::TestEngine engine;
    vibe::commands::CommandDispatcher dispatcher (engine.engine());
    REQUIRE (dispatcher.dispatch ("project.new", json::object()).ok());
    auto& project = *dispatcher.context().project();
    const auto folder = project.audioRoot().getChildFile (vibe::model::projectFiles::audioFolderName);
    REQUIRE (folder.createDirectory().wasOk());
    const auto store = [&] (const vibe::model::WorkRunner& runner)
    {
        const auto recorded = folder.getChildFile ("recording_1.wav");
        REQUIRE (vibe::test::writeSineWav (recorded, 1.0, 440.0));
        const auto stored = vibe::model::storeRecordedAudioFile (project, recorded, runner);
        CHECK_FALSE (recorded.exists());
        REQUIRE (std::holds_alternative<vibe::model::StoredAudioFile> (stored));
        return std::get<vibe::model::StoredAudioFile> (stored).file;
    };
    int calls = 0;
    const auto inBackground = store (
        [&] (const std::function<void()>& work)
        {
            ++calls;
            std::async (std::launch::async, work).get();
        });
    CHECK (calls == 1);
    CHECK (inBackground.existsAsFile());
    CHECK (store ({}) == inBackground);
}

#if JUCE_LINUX
TEST_CASE ("T-213 AC1 the helper threads of a render have no real-time priority", "[render][realtime]")
{
    const auto policyOfNewThread = []
    {
        std::promise<void> done;
        std::thread thread ([wait = done.get_future()] { wait.wait(); });
        (void)tracktion::graph::setThreadPriority (thread, 10); // refused to users without the right to it
        int policy = -1;
        sched_param parameters{};
        const int failed = pthread_getschedparam (thread.native_handle(), &policy, &parameters);
        done.set_value();
        thread.join();
        CHECK (failed == 0);
        return policy;
    };
    const auto forPlayback = policyOfNewThread();
    {
        const vibe::ScopedRenderThreads render;
        CHECK (policyOfNewThread() == SCHED_OTHER);
    }
    CHECK (policyOfNewThread() == forPlayback);
}
#endif
