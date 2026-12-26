// T-080: A/B comparison of project versions (version.setAB, version.toggleAB) and switches that keep the transport.
// T-104: the playhead keeps running through a toggle, however long the version load takes.

#include "support/AudioFixtures.h"
#include "support/OwnTime.h"
#include "support/TestEngine.h"
#include "vibe/FolderDeleter.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Transport.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if JUCE_LINUX
#include <sys/resource.h>
#endif

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;

namespace
{
using Clock = std::chrono::steady_clock;

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump().substr (0, 2000));
    REQUIRE (result.ok());
    return result.value();
}

vibe::commands::CommandError failure (CommandDispatcher& dispatcher, std::string_view method,
                                      const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    return result.error();
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

/** project.get without what describes the file or the comparison rather than the version's state. */
json state (const json& snapshot)
{
    auto copy = snapshot;
    copy.erase ("dirty");
    copy.erase ("ab");
    return copy;
}

json state (CommandDispatcher& dispatcher)
{
    return state (call (dispatcher, "project.get"));
}

double secondsSince (Clock::time_point start)
{
    return std::chrono::duration<double> (Clock::now() - start).count();
}

void pumpFor (double seconds)
{
    vibe::test::pumpMessageLoop (static_cast<int> (seconds * 1000.0));
}

/** transport.get and the time it was read (the middle of the call). */
std::pair<json, Clock::time_point> timedTransport (CommandDispatcher& dispatcher)
{
    const auto started = Clock::now();
    auto transport = call (dispatcher, "transport.get");
    const auto finished = Clock::now();
    return {std::move (transport), started + (finished - started) / 2};
}

/** T-106: logs the phases of every version switch of a dispatcher (CommandContext::versionSwitchPhaseHookForTests):
    when each happened, the message thread's CPU time and context switches (Linux: voluntary = it waited, involuntary
    = it was preempted), the null device's blocks, overruns and resyncs (the audio thread fell > 50 ms behind and
    dropped that time), and the open project's play head. print() writes one line per phase, so a slow or
    discontinuous toggle shows where the time went. */
class SwitchPhaseLog
{
public:
    using Phase = vibe::commands::CommandContext::VersionSwitchPhase;

    SwitchPhaseLog (CommandDispatcher& dispatcherToWatch, vibe::test::TestEngine& testEngineToUse)
        : dispatcher (dispatcherToWatch)
        , testEngine (testEngineToUse)
    {
        dispatcher.context().versionSwitchPhaseHookForTests = [this] (Phase phase) { record (phase); };
    }

    ~SwitchPhaseLog() { dispatcher.context().versionSwitchPhaseHookForTests = nullptr; }

    SwitchPhaseLog (const SwitchPhaseLog&) = delete;
    SwitchPhaseLog& operator= (const SwitchPhaseLog&) = delete;

    void clear() { entries.clear(); }

    /** When `phase` of the last switch happened, if it did. */
    [[nodiscard]] std::optional<Clock::time_point> timeOf (Phase phase) const
    {
        for (const auto& entry : entries)
            if (entry.phase == phase)
                return entry.at;
        return std::nullopt;
    }

    /** Play head position (seconds) of the open project at `phase`, if logged. */
    [[nodiscard]] std::optional<double> positionAt (Phase phase) const
    {
        for (const auto& entry : entries)
            if (entry.phase == phase)
                return entry.playheadSeconds;
        return std::nullopt;
    }

    /** Like print(), plus when the new version's play head effectively started: a reading `afterSeconds` at
        `afterAt` (normal speed, no wrap in between) means it started at the resume point
        `afterAt - (afterSeconds - resumeAt)`; "start latency" is that minus playStarted (the end of playFrom). */
    void print (const std::string& label, double afterSeconds, Clock::time_point afterAt) const
    {
        print (label);
        const auto played = timeOf (Phase::playStarted);
        if (!played)
            return;
        const auto resumeAt = entries.back().transportSeconds;
        const auto sincePlay = std::chrono::duration<double> (afterAt - *played).count();
        std::cout << "T-106 resume (" << label << "): resume point " << resumeAt << " s, start latency "
                  << (sincePlay - (afterSeconds - resumeAt)) * 1000.0 << " ms" << std::endl;
    }

    void print (const std::string& label) const
    {
        if (entries.empty())
            return;
        const auto& first = entries.front();
        std::cout << "T-106 phases (" << label << "):";
        for (const auto& entry : entries)
            std::cout << " | " << nameOf (entry.phase) << " +"
                      << std::chrono::duration<double, std::milli> (entry.at - first.at).count() << " ms cpu +"
                      << (entry.cpuSeconds - first.cpuSeconds) * 1000.0 << " ms vcsw +"
                      << (entry.voluntarySwitches - first.voluntarySwitches) << " ivcsw +"
                      << (entry.involuntarySwitches - first.involuntarySwitches) << " blocks +"
                      << (entry.blocks - first.blocks) << " overruns +" << (entry.overruns - first.overruns)
                      << " resyncs +" << (entry.resyncs - first.resyncs) << " playhead " << entry.playheadSeconds
                      << " s";
        std::cout << std::endl;
    }

    /** The null device's resync count now (0 without one). */
    [[nodiscard]] std::uint64_t resyncs() const
    {
        const auto* device = nullDevice();
        return device != nullptr ? device->getResyncCount() : 0;
    }

private:
    struct Entry
    {
        Phase phase;
        Clock::time_point at;
        double cpuSeconds = 0.0;
        long voluntarySwitches = 0;
        long involuntarySwitches = 0;
        std::uint64_t blocks = 0, overruns = 0, resyncs = 0;
        double playheadSeconds = 0.0;
        double transportSeconds = 0.0; // the stored position: at playStarted the resume point playFrom was given
    };

    static const char* nameOf (Phase phase)
    {
        switch (phase)
        {
        case Phase::requested:
            return "requested";
        case Phase::loaded:
            return "loaded";
        case Phase::changesKept:
            return "changesKept";
        case Phase::oldStopped:
            return "oldStopped";
        case Phase::replaced:
            return "replaced";
        case Phase::contextAllocated:
            return "contextAllocated";
        case Phase::playStarted:
            return "playStarted";
        }
        return "?";
    }

    [[nodiscard]] vibe::audio::NullRealtimeAudioIODevice* nullDevice() const
    {
        return vibe::audio::asNullRealtimeDevice (
            testEngine.engine().getDeviceManager().deviceManager.getCurrentAudioDevice());
    }

    void record (Phase phase)
    {
        Entry entry{phase, Clock::now()};
#if JUCE_LINUX
        rusage usage{};
        if (getrusage (RUSAGE_THREAD, &usage) == 0)
        {
            entry.cpuSeconds = static_cast<double> (usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
                               static_cast<double> (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) * 1.0e-6;
            entry.voluntarySwitches = usage.ru_nvcsw;
            entry.involuntarySwitches = usage.ru_nivcsw;
        }
#endif
        if (const auto* device = nullDevice())
        {
            entry.blocks = device->getCallbackCount();
            entry.overruns = device->getOverrunCount();
            entry.resyncs = device->getResyncCount();
        }
        if (auto* project = dispatcher.context().project())
        {
            entry.playheadSeconds = vibe::model::playheadTime (project->edit()).inSeconds();
            entry.transportSeconds = project->edit().getTransport().getPosition().inSeconds();
        }
        if (phase == Phase::requested)
            entries.clear();
        entries.push_back (entry);
    }

    CommandDispatcher& dispatcher;
    vibe::test::TestEngine& testEngine;
    std::vector<Entry> entries;
};

std::string firstTrackId (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").at ("tracks")[0].at ("id").get<std::string>();
}

/** A saved project (120 BPM, one MIDI track "Lead") with versions v1 (as is) and v2 (track renamed, an audio track
    added). Leaves the project on v2. */
juce::File projectWithTwoVersions (CommandDispatcher& dispatcher, const vibe::test::TempDir& dir)
{
    const auto folder = dir.file ("Song.vibe");
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    call (dispatcher, "version.save", {{"name", "A mix"}});
    call (dispatcher, "track.rename", {{"trackId", firstTrackId (dispatcher)}, {"name", "Lead B"}});
    call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Vox"}});
    call (dispatcher, "version.save", {{"name", "B mix"}});
    return folder;
}

/** A 16-track project (12 MIDI tracks with the built-in synth, an EQ and a clip of 64 notes, 4 audio tracks with a
    10 s clip and a compressor), saved, with version v1 and a v2 that changes every track's volume and the tempo. */
void sixteenTrackProject (CommandDispatcher& dispatcher, const vibe::test::TempDir& dir)
{
    const auto wav = dir.file ("loop.wav");
    REQUIRE (vibe::test::writeSineWav (wav, 10.0, 220.0, 48000.0, 2));

    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    std::vector<std::string> trackIds;
    for (int i = 0; i < 12; ++i)
    {
        const auto track =
            call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Synth " + std::to_string (i + 1)}})
                .at ("track");
        const auto trackId = track.at ("id").get<std::string>();
        trackIds.push_back (trackId);
        call (dispatcher, "device.addInstrument", {{"trackId", trackId}, {"pluginId", "synth"}});
        call (dispatcher, "device.addEffect", {{"trackId", trackId}, {"pluginId", "eq"}});
        const auto clip =
            call (dispatcher, "clip.createMidi", {{"trackId", trackId}, {"start", 0.0}, {"length", 32.0}}).at ("clip");
        json notes = json::array();
        for (int n = 0; n < 64; ++n)
            notes.push_back ({{"pitch", 48 + (n * 7 + i) % 36}, {"start", n * 0.5}, {"length", 0.5}});
        call (dispatcher, "notes.add", {{"clipId", clip.at ("id")}, {"notes", notes}});
    }
    for (int i = 0; i < 4; ++i)
    {
        const auto track =
            call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Audio " + std::to_string (i + 1)}})
                .at ("track");
        const auto trackId = track.at ("id").get<std::string>();
        trackIds.push_back (trackId);
        call (dispatcher, "clip.importAudio", {{"trackId", trackId}, {"filePath", pathOf (wav)}, {"start", 0.0}});
        call (dispatcher, "device.addEffect", {{"trackId", trackId}, {"pluginId", "compressor"}});
    }
    REQUIRE (call (dispatcher, "project.get").at ("tracks").size() == 16);

    call (dispatcher, "project.save", {{"path", pathOf (dir.file ("Big.vibe"))}});
    call (dispatcher, "version.save", {{"name", "A"}});
    for (const auto& trackId : trackIds)
        call (dispatcher, "mixer.setVolume", {{"trackId", trackId}, {"volumeDb", -6.0}});
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 124.0}});
    call (dispatcher, "version.save", {{"name", "B"}});
}
} // namespace

TEST_CASE ("T-080 AC1 toggling during headless playback swaps project.get to the other version and playback continues "
           "from the same position within 50 ms",
           "[versions][ab][realtime]")
{
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    vibe::test::TempDir dir;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        SwitchPhaseLog phases (dispatcher, testEngine);
        projectWithTwoVersions (dispatcher, dir);
        const auto v2State = state (dispatcher);
        call (dispatcher, "version.switch", {{"id", "v1"}});
        const auto v1State = state (dispatcher);
        REQUIRE (v1State != v2State);

        const auto set = call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}});
        CHECK (set.at ("ab") == json ({{"a", "v1"}, {"b", "v2"}, {"active", "a"}}));
        CHECK_FALSE (set.contains ("autoVersion"));

        constexpr double playedFrom = 1.0;
        call (dispatcher, "transport.setPosition", {{"position", playedFrom}});
        REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
        pumpFor (0.6);

        // Both versions have the same tempo (120 BPM), so the position carried in beats is the same time position.
        for (const auto& [slot, expected] :
             {std::pair{"b", &v2State}, std::pair{"a", &v1State}, std::pair{"b", &v2State}})
        {
            const auto [before, beforeAt] = timedTransport (dispatcher);
            REQUIRE (before.at ("playing") == true);
            const auto started = Clock::now();
            const auto toggled = call (dispatcher, "version.toggleAB");
            const auto took = secondsSince (started);

            // The real discontinuity: how far the playhead of the new version is from where uninterrupted playback
            // would be (the old position plus the wall time elapsed), measured once the new version plays.
            pumpFor (0.15);
            const auto [after, afterAt] = timedTransport (dispatcher);
            const auto elapsed = std::chrono::duration<double> (afterAt - beforeAt).count();
            const auto discontinuity =
                after.at ("positionSeconds").get<double>() - before.at ("positionSeconds").get<double>() - elapsed;
            std::cout << "T-080 AC1 measurement: toggle to " << slot << " took " << took * 1000.0
                      << " ms, position before " << before.at ("positionSeconds").get<double>() << " s, "
                      << elapsed * 1000.0 << " ms later " << after.at ("positionSeconds").get<double>()
                      << " s, discontinuity " << discontinuity * 1000.0 << " ms" << std::endl;
            phases.print (std::string ("T-080 AC1 toggle to ") + slot, after.at ("positionSeconds").get<double>(),
                          afterAt);
            CHECK (std::abs (discontinuity) <= 0.05);

            const auto& transport = toggled.at ("transport");
            CHECK (transport.at ("playing") == true);
            CHECK (toggled.at ("ab").at ("active") == slot);
            CHECK (transport.at ("ab") == toggled.at ("ab"));
            CHECK_FALSE (toggled.contains ("autoVersion"));
            CHECK (state (toggled.at ("project")) == *expected);
            CHECK (state (dispatcher) == *expected);
            CHECK (call (dispatcher, "project.get").at ("ab").at ("active") == slot);

            // Playback goes on in the other version, at the normal speed (neither stalled nor jumping ahead).
            pumpFor (0.5);
            const auto later = call (dispatcher, "transport.get");
            CHECK (later.at ("playing") == true);
            CHECK (later.at ("positionSeconds").get<double>() > after.at ("positionSeconds").get<double>() + 0.3);
            CHECK (later.at ("positionSeconds").get<double>() <
                   after.at ("positionSeconds").get<double>() + 0.5 + 0.15);
        }

        SECTION ("T-189 transport.stop after the toggles returns to where playback started")
        {
            CHECK (call (dispatcher, "transport.stop").at ("position").get<double>() ==
                   Catch::Approx (playedFrom).margin (1.0e-6));
        }

        SECTION ("toggling while stopped keeps the position and stays stopped")
        {
            call (dispatcher, "transport.stop");
            call (dispatcher, "transport.setPosition", {{"position", 6.5}});
            const auto toggled = call (dispatcher, "version.toggleAB");
            CHECK (toggled.at ("transport").at ("playing") == false);
            CHECK (toggled.at ("transport").at ("position").get<double>() == Catch::Approx (6.5).margin (1.0e-6));
            pumpFor (0.3);
            CHECK (call (dispatcher, "transport.get").at ("playing") == false);
        }

        SECTION ("version.switch keeps the transport too")
        {
            const auto before = call (dispatcher, "transport.get");
            const auto switched = call (dispatcher, "version.switch", {{"id", "v1"}});
            const auto after = call (dispatcher, "transport.get");
            CHECK (after.at ("playing") == true);
            CHECK (after.at ("positionSeconds").get<double>() >= before.at ("positionSeconds").get<double>() - 0.05);
            CHECK (after.at ("positionSeconds").get<double>() <= before.at ("positionSeconds").get<double>() + 0.5);
            CHECK (switched.at ("project").at ("ab").at ("active") == "a");
        }
        call (dispatcher, "transport.stop");
    }
}

TEST_CASE ("T-080 AC2 a toggle on a 16-track project completes in less than 500 ms", "[versions][ab][realtime]")
{
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    vibe::test::TempDir dir;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        SwitchPhaseLog phases (dispatcher, testEngine);
        sixteenTrackProject (dispatcher, dir);
        // The project is on v2 (B is active), so the first toggle goes to A.
        REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).at ("ab").at ("active") == "b");
        REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
        pumpFor (0.3);

        const vibe::test::OwnTime ownTime; // T-215: not the time in which other programs have the CPU
        std::vector<double> millis;
        std::vector<double> wallMillis;
        for (int i = 0; i < 6; ++i)
        {
            const auto span = ownTime.start();
            const auto toggled = call (dispatcher, "version.toggleAB");
            millis.push_back (span.milliseconds());
            wallMillis.push_back (span.wallMilliseconds());
            phases.print ("T-080 AC2 toggle " + std::to_string (i + 1) + ", " + std::to_string (millis.back()) + " ms");
            CHECK (toggled.at ("transport").at ("playing") == true);
            CHECK (toggled.at ("project").at ("tempoBpm") == (i % 2 == 0 ? 120.0 : 124.0));
            CHECK (toggled.at ("project").at ("tracks").size() == 16);
            pumpFor (0.2); // the message loop runs between two requests in the real engine
        }
        call (dispatcher, "transport.stop");

        std::cout << "T-080 AC2 measurement: toggle times (ms):";
        for (const auto ms : millis)
            std::cout << " " << ms;
        std::cout << "; wall times (ms):";
        for (const auto ms : wallMillis)
            std::cout << " " << ms;
        std::cout << std::endl;
        for (const auto ms : millis)
            CHECK (ms < 500.0);
    }
}

TEST_CASE ("T-215 AC1 a toggle does not wait until the disk has deleted the temporary folder of the old project",
           "[versions][ab]")
{
    vibe::test::TempDir dir;
    juce::File staging;
    std::promise<void> diskAnswers; // outlives the engine, whose thread waits for it
    {
        vibe::test::TestEngine testEngine;
        CommandDispatcher dispatcher (testEngine.engine());
        const auto wav = dir.file ("sine.wav");
        REQUIRE (vibe::test::writeSineWav (wav, 0.5, 220.0, 48000.0, 2));
        call (dispatcher, "project.new");
        const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
        call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (wav)}, {"start", 0.0}});
        call (dispatcher, "project.save", {{"path", pathOf (dir.file ("Song.vibe"))}});
        call (dispatcher, "version.save", {{"name", "A"}});
        call (dispatcher, "version.save", {{"name", "B"}});
        call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}});
        staging = dispatcher.context().project()->stagingRoot();
        REQUIRE (staging.isDirectory()); // from before the first save

        auto* deleter = vibe::folderDeleter (testEngine.engine());
        REQUIRE (deleter != nullptr);
        // A stuck disk, until this test releases it; a toggle that waited for it would take 10 s.
        deleter->setHookForTests ([released = diskAnswers.get_future().share()]
                                  { (void)released.wait_for (std::chrono::seconds (10)); });
        const vibe::test::OwnTime ownTime;
        const auto span = ownTime.start();
        call (dispatcher, "version.toggleAB");
        CHECK (span.milliseconds() < 500.0);
        CHECK (staging.isDirectory());
        diskAnswers.set_value();
    }
    CHECK_FALSE (staging.exists()); // quitting waits for it
}

TEST_CASE ("T-080 AC3 toggling never loses unsaved edits: they are saved as an automatic version first",
           "[versions][ab]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    projectWithTwoVersions (dispatcher, dir);
    call (dispatcher, "version.switch", {{"id", "v1"}});
    REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).at ("ab").at ("active") == "a");
    const auto v1State = state (dispatcher);

    // Unsaved edits in slot A.
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 97.0}});
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Edited in A"}});
    const auto editedA = state (dispatcher);
    REQUIRE (editedA != v1State);

    const auto toB = call (dispatcher, "version.toggleAB");
    REQUIRE (toB.contains ("autoVersion"));
    const auto kept = toB.at ("autoVersion");
    CHECK (kept.at ("id") == "v3");
    CHECK (kept.at ("auto") == true);
    CHECK (kept.at ("name") == "Before switching to v2");
    CHECK (kept.at ("parent") == "v1");
    // Slot A now holds the edited state; B is active.
    CHECK (toB.at ("ab") == json ({{"a", "v3"}, {"b", "v2"}, {"active", "b"}}));
    CHECK (state (dispatcher).at ("tempoBpm") == 120.0);

    const auto list = call (dispatcher, "version.list");
    REQUIRE (list.at ("versions").size() == 3);
    CHECK (list.at ("versions")[2] == kept);

    SECTION ("toggling back returns to the edited state")
    {
        const auto toA = call (dispatcher, "version.toggleAB");
        CHECK_FALSE (toA.contains ("autoVersion"));
        CHECK (state (dispatcher) == editedA);
        CHECK (toA.at ("ab") == json ({{"a", "v3"}, {"b", "v2"}, {"active", "a"}}));
        // Clean toggles create no further versions.
        call (dispatcher, "version.toggleAB");
        call (dispatcher, "version.toggleAB");
        CHECK (state (dispatcher) == editedA);
        CHECK (call (dispatcher, "version.list").at ("versions").size() == 3);
    }

    SECTION ("edits in slot B are kept too")
    {
        call (dispatcher, "track.rename", {{"trackId", firstTrackId (dispatcher)}, {"name", "Edited in B"}});
        const auto editedB = state (dispatcher);
        const auto toA = call (dispatcher, "version.toggleAB");
        REQUIRE (toA.contains ("autoVersion"));
        CHECK (toA.at ("autoVersion").at ("id") == "v4");
        CHECK (toA.at ("ab") == json ({{"a", "v3"}, {"b", "v4"}, {"active", "a"}}));
        CHECK (state (dispatcher) == editedA);
        call (dispatcher, "version.toggleAB");
        CHECK (state (dispatcher) == editedB);
    }

    SECTION ("a change still in an open live gesture is kept")
    {
        call (dispatcher, "version.toggleAB"); // back to A (edited, versioned as v3)
        const auto trackId = firstTrackId (dispatcher);
        call (dispatcher, "mixer.setVolume",
              {{"trackId", trackId}, {"volumeDb", -12.0}, {"gesture", {{"id", "g1"}, {"phase", "begin"}}}});
        const auto toB2 = call (dispatcher, "version.toggleAB");
        REQUIRE (toB2.contains ("autoVersion"));
        const auto liveId = toB2.at ("autoVersion").at ("id").get<std::string>();
        CHECK (toB2.at ("ab").at ("a") == liveId);
        call (dispatcher, "version.toggleAB");
        CHECK (call (dispatcher, "project.get").at ("tracks")[0].at ("volumeDb").get<double>() ==
               Catch::Approx (-12.0).margin (0.01));
    }
}

TEST_CASE ("T-080 version.setAB picks the active slot from the current state and validates its versions",
           "[versions][ab]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());

    SECTION ("an unsaved project has no versions")
    {
        call (dispatcher, "project.new");
        CHECK (failure (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).code == ErrorCode::noPath);
        CHECK (failure (dispatcher, "version.toggleAB").code == ErrorCode::noPath);
    }

    projectWithTwoVersions (dispatcher, dir); // on v2, clean
    const auto v2State = state (dispatcher);

    SECTION ("errors change nothing")
    {
        CHECK (failure (dispatcher, "version.toggleAB").code == ErrorCode::abNotSet);
        const auto same = failure (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v1"}});
        CHECK (same.code == ErrorCode::invalidParams);
        CHECK (same.data.at ("path") == "params.b");
        const auto missing = failure (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v7"}});
        CHECK (missing.code == ErrorCode::versionNotFound);
        CHECK (missing.data.at ("versionId") == "v7");
        CHECK (failure (dispatcher, "version.setAB", {{"a", "../v1"}, {"b", "v2"}}).code == ErrorCode::versionNotFound);
        CHECK_FALSE (call (dispatcher, "project.get").contains ("ab"));
        CHECK_FALSE (call (dispatcher, "transport.get").contains ("ab"));
    }

    SECTION ("the state is version b: B becomes active, nothing is loaded and the undo history is kept")
    {
        const auto set = call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}});
        CHECK (set.at ("ab") == json ({{"a", "v1"}, {"b", "v2"}, {"active", "b"}}));
        CHECK_FALSE (set.contains ("autoVersion"));
        CHECK (state (set.at ("project")) == v2State);
        CHECK (call (dispatcher, "edit.getHistory").at ("canUndo") == true);
        CHECK (call (dispatcher, "transport.get").at ("ab") == set.at ("ab"));

        const auto toggled = call (dispatcher, "version.toggleAB");
        CHECK (toggled.at ("ab").at ("active") == "a");
        CHECK (state (dispatcher).at ("tracks").size() == 1);
    }

    SECTION ("T-080 review 3: unversioned edits of version a or b go into that slot, which stays active, and nothing "
             "is loaded")
    {
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 140.0}});
        const auto edited = state (dispatcher);
        const auto set = call (dispatcher, "version.setAB", {{"a", "v2"}, {"b", "v1"}});
        REQUIRE (set.contains ("autoVersion"));
        CHECK (set.at ("autoVersion").at ("id") == "v3");
        CHECK (set.at ("autoVersion").at ("auto") == true);
        CHECK (set.at ("autoVersion").at ("parent") == "v2");
        CHECK (set.at ("autoVersion").at ("name") == "Edits kept in A/B slot A");
        CHECK (set.at ("ab") == json ({{"a", "v3"}, {"b", "v1"}, {"active", "a"}}));
        // Not loaded: the edited state and its undo history stay.
        CHECK (state (dispatcher) == edited);
        CHECK (state (set.at ("project")) == edited);
        CHECK (call (dispatcher, "edit.getHistory").at ("canUndo") == true);

        // Toggling goes to B without another automatic version and back to the edited state.
        const auto toB = call (dispatcher, "version.toggleAB");
        CHECK_FALSE (toB.contains ("autoVersion"));
        CHECK (toB.at ("ab") == json ({{"a", "v3"}, {"b", "v1"}, {"active", "b"}}));
        CHECK (state (dispatcher).at ("tracks").size() == 1);
        const auto toA = call (dispatcher, "version.toggleAB");
        CHECK_FALSE (toA.contains ("autoVersion"));
        CHECK (state (dispatcher) == edited);
        CHECK (call (dispatcher, "version.list").at ("versions").size() == 3);
    }

    SECTION ("T-080 review 3: edits of version b go into slot B")
    {
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 140.0}});
        const auto set = call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}});
        REQUIRE (set.contains ("autoVersion"));
        CHECK (set.at ("autoVersion").at ("name") == "Edits kept in A/B slot B");
        CHECK (set.at ("ab") == json ({{"a", "v1"}, {"b", "v3"}, {"active", "b"}}));
        CHECK (state (dispatcher).at ("tempoBpm") == 140.0);
    }

    SECTION ("unversioned changes of a version in neither slot: version a is loaded after keeping them")
    {
        call (dispatcher, "version.save", {{"name", "C"}}); // v3, the current version
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 140.0}});
        const auto set = call (dispatcher, "version.setAB", {{"a", "v2"}, {"b", "v1"}});
        REQUIRE (set.contains ("autoVersion"));
        CHECK (set.at ("autoVersion").at ("id") == "v4");
        CHECK (set.at ("autoVersion").at ("parent") == "v3");
        CHECK (set.at ("ab") == json ({{"a", "v2"}, {"b", "v1"}, {"active", "a"}}));
        CHECK (state (dispatcher) == v2State);
    }

    SECTION ("version.switch and version.save update the pair; project.new and save-as clear it")
    {
        call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}});
        call (dispatcher, "version.switch", {{"id", "v1"}});
        CHECK (call (dispatcher, "project.get").at ("ab") == json ({{"a", "v1"}, {"b", "v2"}, {"active", "a"}}));

        // Saving a version in the active slot moves the slot to it.
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 100.0}});
        const auto v3 = call (dispatcher, "version.save", {{"name", "A tweak"}}).at ("version");
        CHECK (call (dispatcher, "project.get").at ("ab") ==
               json ({{"a", v3.at ("id")}, {"b", "v2"}, {"active", "a"}}));

        // A version in neither slot: no slot is active, toggling goes to A.
        call (dispatcher, "version.switch", {{"id", "v1"}});
        CHECK (call (dispatcher, "project.get").at ("ab") == json ({{"a", "v3"}, {"b", "v2"}}));
        const auto toggled = call (dispatcher, "version.toggleAB");
        CHECK (toggled.at ("ab") == json ({{"a", "v3"}, {"b", "v2"}, {"active", "a"}}));
        CHECK (state (dispatcher).at ("tempoBpm") == 100.0);

        SECTION ("save as")
        {
            call (dispatcher, "project.save", {{"path", pathOf (dir.file ("Copy.vibe"))}});
            CHECK_FALSE (call (dispatcher, "project.get").contains ("ab"));
            CHECK (failure (dispatcher, "version.toggleAB").code == ErrorCode::abNotSet);
        }
        SECTION ("project.new")
        {
            call (dispatcher, "project.new");
            CHECK_FALSE (call (dispatcher, "project.get").contains ("ab"));
        }
        SECTION ("project.open")
        {
            call (dispatcher, "project.open", {{"path", pathOf (dir.file ("Song.vibe"))}});
            CHECK_FALSE (call (dispatcher, "project.get").contains ("ab"));
        }
    }
}

TEST_CASE ("T-080 AC1 the position is carried in beats: with different tempos the same bar and beat plays on",
           "[versions][ab]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    projectWithTwoVersions (dispatcher, dir); // v1 and v2 at 120 BPM
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 60.0}});
    call (dispatcher, "version.save", {{"name", "Slow"}}); // v3 at 60 BPM
    REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v3"}}).at ("ab").at ("active") == "b");

    call (dispatcher, "transport.setPosition", {{"position", 8.0}});
    REQUIRE (call (dispatcher, "transport.get").at ("positionSeconds").get<double>() == Catch::Approx (8.0));
    const auto toA = call (dispatcher, "version.toggleAB").at ("transport");
    CHECK (toA.at ("tempoBpm") == 120.0);
    CHECK (toA.at ("position").get<double>() == Catch::Approx (8.0).margin (1.0e-6));
    CHECK (toA.at ("positionSeconds").get<double>() == Catch::Approx (4.0).margin (1.0e-6));
    const auto toB = call (dispatcher, "version.toggleAB").at ("transport");
    CHECK (toB.at ("position").get<double>() == Catch::Approx (8.0).margin (1.0e-6));
    CHECK (toB.at ("positionSeconds").get<double>() == Catch::Approx (8.0).margin (1.0e-6));
}

TEST_CASE ("T-080 review 4: a live gesture open during a toggle does not change the other version",
           "[versions][ab][gestures]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    projectWithTwoVersions (dispatcher, dir);
    call (dispatcher, "version.switch", {{"id", "v1"}});
    REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).at ("ab").at ("active") == "a");

    // A fader drag in A is still in progress when the user toggles to B.
    const auto trackA = firstTrackId (dispatcher);
    call (dispatcher, "mixer.setVolume",
          {{"trackId", trackA}, {"volumeDb", -12.0}, {"gesture", {{"id", "drag"}, {"phase", "begin"}}}});
    const auto toB = call (dispatcher, "version.toggleAB");
    REQUIRE (toB.contains ("autoVersion"));
    const auto bState = state (dispatcher);
    const auto trackB = firstTrackId (dispatcher);
    REQUIRE (trackB == trackA); // the same track exists in both versions
    const auto volumeOf = [&dispatcher]
    { return call (dispatcher, "project.get").at ("tracks")[0].at ("volumeDb").get<double>(); };
    const auto bVolume = volumeOf();
    REQUIRE (bVolume != Catch::Approx (-12.0).margin (0.01));

    // The rest of the drag changes nothing in B.
    call (dispatcher, "mixer.setVolume",
          {{"trackId", trackB}, {"volumeDb", -20.0}, {"gesture", {{"id", "drag"}, {"phase", "update"}}}});
    CHECK (volumeOf() == Catch::Approx (bVolume));
    call (dispatcher, "mixer.setVolume",
          {{"trackId", trackB}, {"volumeDb", -30.0}, {"gesture", {{"id", "drag"}, {"phase", "end"}}}});
    CHECK (volumeOf() == Catch::Approx (bVolume));
    CHECK (state (dispatcher) == bState);
    CHECK (call (dispatcher, "edit.getHistory").at ("canUndo") == false);
    // B is still exactly its version: toggling away saves no automatic version.
    const auto toA = call (dispatcher, "version.toggleAB");
    CHECK_FALSE (toA.contains ("autoVersion"));
    // A kept the value the drag had reached before the toggle.
    CHECK (volumeOf() == Catch::Approx (-12.0).margin (0.01));

    SECTION ("after its end the id starts a new gesture again")
    {
        call (dispatcher, "mixer.setVolume",
              {{"trackId", trackA}, {"volumeDb", -18.0}, {"gesture", {{"id", "drag"}, {"phase", "update"}}}});
        CHECK (volumeOf() == Catch::Approx (-18.0).margin (0.01));
        call (dispatcher, "mixer.setVolume",
              {{"trackId", trackA}, {"volumeDb", -18.0}, {"gesture", {{"id", "drag"}, {"phase", "end"}}}});
        CHECK (call (dispatcher, "edit.getHistory").at ("canUndo") == true);
    }

    SECTION ("a new gesture with the same id begins normally even before the old one ended")
    {
        call (dispatcher, "mixer.setVolume",
              {{"trackId", trackA}, {"volumeDb", -6.0}, {"gesture", {{"id", "knob"}, {"phase", "begin"}}}});
        call (dispatcher, "version.toggleAB"); // to B, closing "knob"
        call (dispatcher, "mixer.setVolume",
              {{"trackId", trackB}, {"volumeDb", -3.0}, {"gesture", {{"id", "knob"}, {"phase", "begin"}}}});
        CHECK (volumeOf() == Catch::Approx (-3.0).margin (0.01));
        call (dispatcher, "mixer.setVolume",
              {{"trackId", trackB}, {"volumeDb", -4.0}, {"gesture", {{"id", "knob"}, {"phase", "end"}}}});
        CHECK (volumeOf() == Catch::Approx (-4.0).margin (0.01));
        CHECK (call (dispatcher, "edit.getHistory").at ("canUndo") == true);
    }
}

namespace
{
/** How a test version load is slowed down (T-104). */
enum class SlowLoad
{
    oldVersionPlaysOn, ///< the message thread is busy, the audio device keeps running
    audioStalls,       ///< the load also holds the audio callback lock, so the old version's play head stands still
};

/** Makes every version load of `dispatcher` take `delay` longer, in the way `how` says. */
void slowVersionLoads (CommandDispatcher& dispatcher, vibe::test::TestEngine& testEngine, SlowLoad how,
                       std::chrono::milliseconds delay)
{
    dispatcher.context().versionLoadedHookForTests = [&testEngine, how, delay]
    {
        if (how == SlowLoad::audioStalls)
        {
            const juce::ScopedLock stallAudio (
                testEngine.engine().getDeviceManager().deviceManager.getAudioCallbackLock());
            std::this_thread::sleep_for (delay);
        }
        else
        {
            std::this_thread::sleep_for (delay);
        }
    };
}

using LoopSeconds = std::optional<std::pair<double, double>>;

/** Where uninterrupted playback is `elapsed` seconds after `position`, with an optional loop [start, end) in
    seconds that playback wraps at once it reaches its end. Playback from outside the loop starts at its start
    (Tracktion). */
double continuedPosition (double position, double elapsed, LoopSeconds loop)
{
    if (!loop)
        return position + elapsed;
    const auto start = position >= loop->first && position < loop->second ? position : loop->first;
    auto continued = start + elapsed;
    if (continued >= loop->second)
        continued = loop->first + std::fmod (continued - loop->first, loop->second - loop->first);
    return continued;
}

/** `actual - expected`, with a loop taken modulo its length (a reading right at the loop end may already have
    wrapped, or not yet). */
double discontinuityOf (double actual, double expected, LoopSeconds loop)
{
    auto discontinuity = actual - expected;
    if (loop)
    {
        const auto length = loop->second - loop->first;
        if (discontinuity > length / 2)
            discontinuity -= length;
        else if (discontinuity < -length / 2)
            discontinuity += length;
    }
    return discontinuity;
}

/** Toggles A/B three times during playback with every version load slowed down by `delay` and checks that the
    play head of the other version is where uninterrupted playback would be (within the T-080 AC1 bound, 50 ms).
    `loop` is the project's loop in seconds, if on. */
void checkTogglesKeepThePlayheadRunning (CommandDispatcher& dispatcher, vibe::test::TestEngine& testEngine,
                                         std::chrono::milliseconds delay, LoopSeconds loop)
{
    SwitchPhaseLog phases (dispatcher, testEngine);
    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    pumpFor (0.4);
    for (int i = 0; i < 3; ++i)
    {
        const auto [before, beforeAt] = timedTransport (dispatcher);
        REQUIRE (before.at ("playing") == true);
        const auto started = Clock::now();
        const auto toggled = call (dispatcher, "version.toggleAB");
        const auto took = secondsSince (started);
        CHECK (took >= std::chrono::duration<double> (delay).count());
        CHECK (toggled.at ("transport").at ("playing") == true);

        pumpFor (0.15);
        const auto [after, afterAt] = timedTransport (dispatcher);
        REQUIRE (after.at ("playing") == true);
        const auto elapsed = std::chrono::duration<double> (afterAt - beforeAt).count();
        const auto expected = continuedPosition (before.at ("positionSeconds").get<double>(), elapsed, loop);
        const auto discontinuity = discontinuityOf (after.at ("positionSeconds").get<double>(), expected, loop);
        std::cout << "T-104 AC1 measurement: toggle took " << took * 1000.0 << " ms, position before "
                  << before.at ("positionSeconds").get<double>() << " s, " << elapsed * 1000.0 << " ms later "
                  << after.at ("positionSeconds").get<double>() << " s (expected " << expected << " s), discontinuity "
                  << discontinuity * 1000.0 << " ms" << std::endl;
        phases.print ("T-104 AC1", after.at ("positionSeconds").get<double>(), afterAt);
        CHECK (std::abs (discontinuity) <= 0.05);
        pumpFor (0.2);
    }
    call (dispatcher, "transport.stop");
}
} // namespace

TEST_CASE ("T-104 AC1 with a version load slowed down to 250 ms a toggle during playback still continues where "
           "uninterrupted playback would be, within 50 ms",
           "[versions][ab][realtime]")
{
    constexpr auto delay = std::chrono::milliseconds (250);
    const auto how = GENERATE (SlowLoad::oldVersionPlaysOn, SlowLoad::audioStalls);
    INFO ((how == SlowLoad::audioStalls ? "the audio device stalls during the load" : "the old version plays on"));

    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    vibe::test::TempDir dir;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        projectWithTwoVersions (dispatcher, dir); // 120 BPM, on v2
        REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).at ("ab").at ("active") == "b");
        slowVersionLoads (dispatcher, testEngine, how, delay);
        checkTogglesKeepThePlayheadRunning (dispatcher, testEngine, delay, std::nullopt);
    }
}

TEST_CASE ("T-104 AC1 with a slowed version load the continued position wraps at the loop end",
           "[versions][ab][realtime]")
{
    constexpr auto delay = std::chrono::milliseconds (300);
    const auto how = GENERATE (SlowLoad::oldVersionPlaysOn, SlowLoad::audioStalls);
    INFO ((how == SlowLoad::audioStalls ? "the audio device stalls during the load" : "the old version plays on"));

    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    vibe::test::TempDir dir;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        // Both versions loop beats 1 to 2 (0.5 s to 1 s at 120 BPM), so the 300 ms load always crosses the loop end
        // or ends close to it.
        call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
        call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 1.0}, {"length", 1.0}});
        call (dispatcher, "project.save", {{"path", pathOf (dir.file ("Loop.vibe"))}});
        call (dispatcher, "version.save", {{"name", "A"}});
        call (dispatcher, "track.rename", {{"trackId", firstTrackId (dispatcher)}, {"name", "Lead B"}});
        call (dispatcher, "version.save", {{"name", "B"}});
        REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).at ("ab").at ("active") == "b");
        call (dispatcher, "transport.setPosition", {{"position", 1.0}});

        slowVersionLoads (dispatcher, testEngine, how, delay);
        checkTogglesKeepThePlayheadRunning (dispatcher, testEngine, delay, std::pair{0.5, 1.0});
    }
}

TEST_CASE ("T-104 with the metronome on and a count-in set, slowed toggles in a loop continue within 50 ms without a "
           "count-in and keep the metronome (T-072)",
           "[versions][ab][realtime][metronome]")
{
    constexpr auto delay = std::chrono::milliseconds (300);
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    vibe::test::TempDir dir;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
        call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 1.0}, {"length", 1.0}});
        call (dispatcher, "project.save", {{"path", pathOf (dir.file ("Click.vibe"))}});
        call (dispatcher, "version.save", {{"name", "A"}});
        call (dispatcher, "track.rename", {{"trackId", firstTrackId (dispatcher)}, {"name", "Lead B"}});
        call (dispatcher, "version.save", {{"name", "B"}});
        REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).at ("ab").at ("active") == "b");
        const json metronome = {{"enabled", true}, {"countInBars", 2}, {"levelDb", -3.0}};
        call (dispatcher, "transport.setMetronome", metronome);
        call (dispatcher, "transport.setPosition", {{"position", 1.0}});

        slowVersionLoads (dispatcher, testEngine, SlowLoad::audioStalls, delay);
        // A count-in would start playback 2 bars before the resume point, far outside the 50 ms bound.
        checkTogglesKeepThePlayheadRunning (dispatcher, testEngine, delay, std::pair{0.5, 1.0});

        CHECK (call (dispatcher, "transport.get").at ("metronome") == metronome);
        auto& edit = dispatcher.context().requireProject().edit();
        CHECK (edit.getCountInMode() == tracktion::Edit::CountIn::none);
        CHECK (edit.clickTrackEnabled.get());
    }
}

TEST_CASE ("T-104 review 3: continuedPlayheadTime continues linearly without a loop and wraps like Tracktion with one",
           "[versions][ab]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    auto& edit = dispatcher.context().requireProject().edit();
    const auto continued = [&edit] (double from, double elapsed)
    {
        return vibe::model::continuedPlayheadTime (edit, tracktion::TimePosition::fromSeconds (from),
                                                   tracktion::TimeDuration::fromSeconds (elapsed))
            .inSeconds();
    };

    SECTION ("loop off: from + elapsed, however far")
    {
        call (dispatcher, "transport.setLoop", {{"enabled", false}, {"start", 1.0}, {"length", 2.0}});
        CHECK (continued (1.0, 2.5) == Catch::Approx (3.5));
        CHECK (continued (0.2, 0.0) == Catch::Approx (0.2));
        CHECK (continued (40.0, 100.0) == Catch::Approx (140.0));
    }

    SECTION ("loop on (0.5 s to 1.5 s)")
    {
        call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 1.0}, {"length", 2.0}});
        CHECK (continued (1.2, 0.2) == Catch::Approx (1.4));   // before the loop end
        CHECK (continued (1.42, 0.0) == Catch::Approx (1.42)); // in the last 0.1 s: not snapped
        CHECK (continued (1.2, 0.3) == Catch::Approx (0.5));   // exactly at the loop end: wrapped
        CHECK (continued (1.2, 0.35) == Catch::Approx (0.55)); // one wrap
        CHECK (continued (0.7, 2.45) == Catch::Approx (1.15)); // several wraps
        CHECK (continued (0.2, 0.3) == Catch::Approx (0.8));   // before the loop start: from the start
        CHECK (continued (0.2, 1.3) == Catch::Approx (0.8));   // ... and wrapped
        CHECK (continued (2.0, 0.25) == Catch::Approx (0.75)); // past the loop end: from the start
        CHECK (continued (1.5, 0.0) == Catch::Approx (0.5));   // at the loop end: from the start
    }
}

TEST_CASE ("T-104 review 1: playFrom keeps a position in the last 100 ms of the loop instead of jumping to the loop "
           "start",
           "[versions][ab][realtime]")
{
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
    call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 1.0}, {"length", 2.0}}); // 0.5 s to 1.5 s
    auto& project = dispatcher.context().requireProject();
    // Let Tracktion's MIDI device rescans after the first track settle (they restart the transport, ADR-027).
    call (dispatcher, "transport.play");
    pumpFor (0.5);
    call (dispatcher, "transport.stop");

    const auto resumeAt = GENERATE (1.41, 1.43, 1.44);
    INFO ("resume at " << resumeAt << " s");
    const LoopSeconds loop = std::pair{0.5, 1.5};
    // The reading must be taken before the play head really wraps (60 ms after a resume at 1.44 s). A machine that
    // stalls misses that, which says nothing about playFrom: play again (T-199).
    constexpr int maxAttempts = 5;
    bool measured = false;
    for (int attempt = 1; attempt <= maxAttempts && !measured; ++attempt)
    {
        project.playback().playFrom (tracktion::TimePosition::fromSeconds (resumeAt));
        const auto started = Clock::now();
        pumpFor (0.03);
        const auto [after, afterAt] = timedTransport (dispatcher);
        const auto readWithin = secondsSince (started);
        REQUIRE (after.at ("playing") == true);
        const auto elapsed = std::chrono::duration<double> (afterAt - started).count();
        const auto position = after.at ("positionSeconds").get<double>();
        const auto discontinuity = discontinuityOf (position, continuedPosition (resumeAt, elapsed, loop), loop);
        std::cout << "T-104 playFrom " << resumeAt << " s: " << elapsed * 1000.0 << " ms later " << position
                  << " s, discontinuity " << discontinuity * 1000.0 << " ms" << std::endl;
        if (readWithin < loop->second - resumeAt - 0.01)
        {
            measured = true;
            CHECK (position >= resumeAt); // not at the loop start (no wrap yet)
            CHECK (std::abs (discontinuity) <= 0.05);
        }
        call (dispatcher, "transport.stop");
    }
    if (!measured)
        FAIL ("the machine was too slow: in " << maxAttempts
                                              << " attempts the play head was never read before the loop end");
}

namespace
{
/** What a test version load observes (T-104 review findings 1 and 3). */
struct ToggleTiming
{
    double beforePosition = 0.0; ///< transport.get positionSeconds right before the toggle
    Clock::time_point beforeAt;  ///< when it was read
    Clock::time_point loadedAt;  ///< when the load hook returned
};

/** Like slowVersionLoads, but records when each load returned. */
void timedVersionLoads (CommandDispatcher& dispatcher, vibe::test::TestEngine& testEngine, SlowLoad how,
                        std::chrono::milliseconds delay, ToggleTiming& timing)
{
    dispatcher.context().versionLoadedHookForTests = [&testEngine, how, delay, &timing]
    {
        const auto until = Clock::now() + delay;
        if (how == SlowLoad::audioStalls)
        {
            const juce::ScopedLock stallAudio (
                testEngine.engine().getDeviceManager().deviceManager.getAudioCallbackLock());
            std::this_thread::sleep_until (until);
        }
        else
        {
            std::this_thread::sleep_until (until);
        }
        timing.loadedAt = Clock::now();
    };
}
} // namespace

TEST_CASE ("T-104 review 1: a toggle that resumes 50 to 100 ms before the loop end continues within 50 ms",
           "[versions][ab][realtime]")
{
    const auto how = GENERATE (SlowLoad::oldVersionPlaysOn, SlowLoad::audioStalls);
    INFO ((how == SlowLoad::audioStalls ? "the audio device stalls during the load" : "the old version plays on"));

    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    vibe::test::TempDir dir;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        SwitchPhaseLog phases (dispatcher, testEngine);
        // Both versions loop beats 1 to 3 (0.5 s to 1.5 s at 120 BPM).
        call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
        call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 1.0}, {"length", 2.0}});
        call (dispatcher, "project.save", {{"path", pathOf (dir.file ("Loop.vibe"))}});
        call (dispatcher, "version.save", {{"name", "A"}});
        call (dispatcher, "track.rename", {{"trackId", firstTrackId (dispatcher)}, {"name", "Lead B"}});
        call (dispatcher, "version.save", {{"name", "B"}});
        REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).at ("ab").at ("active") == "b");

        const LoopSeconds loop = std::pair{0.5, 1.5};
        ToggleTiming timing;
        timedVersionLoads (dispatcher, testEngine, how, std::chrono::milliseconds (250), timing);

        // T-199: the last step before the resume point is computed waits until uninterrupted playback is next 90 ms
        // before the loop end. However long the load and the replacement of the project took, only the start of
        // playback itself can then be too late for the case (checked below).
        constexpr double holdBeforeEnd = 0.09;
        constexpr double latestBeforeEnd = 0.05;
        const auto continuedAt = [&] (Clock::time_point at)
        {
            return continuedPosition (timing.beforePosition,
                                      std::chrono::duration<double> (at - timing.beforeAt).count(), loop);
        };
        Clock::time_point heldUntil;
        const auto logPhase = dispatcher.context().versionSwitchPhaseHookForTests;
        dispatcher.context().versionSwitchPhaseHookForTests = [&, logPhase] (SwitchPhaseLog::Phase phase)
        {
            if (phase == SwitchPhaseLog::Phase::contextAllocated)
            {
                const auto now = Clock::now();
                auto wait = loop->second - holdBeforeEnd - continuedAt (now);
                if (wait < 0.0)
                    wait += loop->second - loop->first;
                heldUntil = now + std::chrono::duration_cast<Clock::duration> (std::chrono::duration<double> (wait));
                std::this_thread::sleep_until (heldUntil);
            }
            logPhase (phase);
        };

        REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
        pumpFor (0.3);
        constexpr int togglesToMeasure = 3;
        constexpr int maxToggles = 12;
        int measured = 0;
        for (int i = 0; i < maxToggles && measured < togglesToMeasure; ++i)
        {
            const auto [before, beforeAt] = timedTransport (dispatcher);
            REQUIRE (before.at ("playing") == true);
            timing.beforePosition = before.at ("positionSeconds").get<double>();
            timing.beforeAt = beforeAt;
            const auto toggled = call (dispatcher, "version.toggleAB");
            CHECK (toggled.at ("transport").at ("playing") == true);

            // Playback resumed between the end of the hold and the end of playFrom.
            const auto playStarted = phases.timeOf (SwitchPhaseLog::Phase::playStarted);
            REQUIRE (playStarted.has_value());
            const auto resumedEarliest = loop->second - holdBeforeEnd;
            const auto resumedLatest =
                resumedEarliest + std::chrono::duration<double> (*playStarted - heldUntil).count();
            INFO ("resumed between " << resumedEarliest << " s and " << resumedLatest << " s");
            if (resumedLatest > loop->second - latestBeforeEnd)
            {
                // The machine stalled in between, so this toggle was not the case under test: try again.
                std::cout << "T-104 review 1: toggle " << i + 1 << " missed the case, resumed between "
                          << resumedEarliest << " s and " << resumedLatest << " s" << std::endl;
                phases.print ("T-104 review 1, missed");
                pumpFor (0.2);
                continue;
            }
            ++measured;

            pumpFor (0.15);
            const auto [after, afterAt] = timedTransport (dispatcher);
            REQUIRE (after.at ("playing") == true);
            const auto expected = continuedAt (afterAt);
            const auto discontinuity = discontinuityOf (after.at ("positionSeconds").get<double>(), expected, loop);
            std::cout << "T-104 review 1 measurement: resumed between " << resumedEarliest << " s and " << resumedLatest
                      << " s, later " << after.at ("positionSeconds").get<double>() << " s (expected " << expected
                      << " s), discontinuity " << discontinuity * 1000.0 << " ms" << std::endl;
            phases.print ("T-104 review 1", after.at ("positionSeconds").get<double>(), afterAt);
            CHECK (std::abs (discontinuity) <= 0.05);
            pumpFor (0.2);
        }
        if (measured < togglesToMeasure)
            FAIL ("the machine was too slow: only " << measured << " of " << maxToggles
                                                    << " toggles resumed 50 to 90 ms before the loop end, "
                                                    << togglesToMeasure << " are needed");
        call (dispatcher, "transport.stop");
    }
}

TEST_CASE ("T-104 review 3: slowed toggles between versions with different tempos or loops continue within 50 ms",
           "[versions][ab][realtime]")
{
    struct VersionPlayback
    {
        double bpm;
        LoopSeconds loop;
    };
    struct Case
    {
        const char* name;
        VersionPlayback a, b;
        double startBeats; // in B
    };
    const auto testCase = GENERATE (
        Case{"tempos differ (120 and 90 BPM)", {120.0, std::nullopt}, {90.0, std::nullopt}, 0.5},
        Case{"loops differ (off, and 0.5 s to 2.5 s)", {120.0, std::nullopt}, {120.0, std::pair{0.5, 2.5}}, 4.0});
    const auto how = GENERATE (SlowLoad::oldVersionPlaysOn, SlowLoad::audioStalls);
    INFO (testCase.name << (how == SlowLoad::audioStalls ? ", the audio device stalls during the load"
                                                         : ", the old version plays on"));

    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    vibe::test::TempDir dir;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        SwitchPhaseLog phases (dispatcher, testEngine);
        const auto loopBeats = [] (const VersionPlayback& version)
        {
            return version.loop ? json{{"enabled", true},
                                       {"start", version.loop->first * version.bpm / 60.0},
                                       {"length", (version.loop->second - version.loop->first) * version.bpm / 60.0}}
                                : json{{"enabled", false}, {"start", 0.0}, {"length", 16.0}};
        };
        call (dispatcher, "project.new", {{"tempoBpm", testCase.a.bpm}});
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
        call (dispatcher, "transport.setLoop", loopBeats (testCase.a));
        call (dispatcher, "project.save", {{"path", pathOf (dir.file ("Song.vibe"))}});
        call (dispatcher, "version.save", {{"name", "A"}});
        call (dispatcher, "transport.setTempo", {{"tempoBpm", testCase.b.bpm}});
        call (dispatcher, "transport.setLoop", loopBeats (testCase.b));
        call (dispatcher, "version.save", {{"name", "B"}});
        REQUIRE (call (dispatcher, "version.setAB", {{"a", "v1"}, {"b", "v2"}}).at ("ab").at ("active") == "b");
        call (dispatcher, "transport.setPosition", {{"position", testCase.startBeats}});

        constexpr auto delay = std::chrono::milliseconds (250);
        ToggleTiming timing;
        timedVersionLoads (dispatcher, testEngine, how, delay, timing);

        REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
        pumpFor (0.4);
        bool onB = true;
        for (int i = 0; i < 3; ++i)
        {
            const auto& from = onB ? testCase.b : testCase.a;
            const auto& to = onB ? testCase.a : testCase.b;
            const auto [before, beforeAt] = timedTransport (dispatcher);
            REQUIRE (before.at ("playing") == true);
            timing.beforePosition = before.at ("positionSeconds").get<double>();
            timing.beforeAt = beforeAt;
            const auto toggled = call (dispatcher, "version.toggleAB");
            CHECK (toggled.at ("transport").at ("playing") == true);
            CHECK (toggled.at ("transport").at ("tempoBpm") == Catch::Approx (to.bpm));
            onB = !onB;

            pumpFor (0.15);
            const auto [after, afterAt] = timedTransport (dispatcher);
            REQUIRE (after.at ("playing") == true);
            // Until the load ended the old version's time ran (in its seconds); then the same beat continues in the
            // new version's seconds.
            const auto leftAt = continuedPosition (
                timing.beforePosition, std::chrono::duration<double> (timing.loadedAt - beforeAt).count(), from.loop);
            const auto enteredAt = leftAt * from.bpm / to.bpm;
            const auto expected = continuedPosition (
                enteredAt, std::chrono::duration<double> (afterAt - timing.loadedAt).count(), to.loop);
            const auto discontinuity = discontinuityOf (after.at ("positionSeconds").get<double>(), expected, to.loop);
            std::cout << "T-104 review 3 measurement (" << testCase.name << "): before " << timing.beforePosition
                      << " s, left at " << leftAt << " s, later " << after.at ("positionSeconds").get<double>()
                      << " s (expected " << expected << " s), discontinuity " << discontinuity * 1000.0 << " ms"
                      << std::endl;
            phases.print (std::string ("T-104 review 3, ") + testCase.name, after.at ("positionSeconds").get<double>(),
                          afterAt);
            CHECK (std::abs (discontinuity) <= 0.05);
            pumpFor (0.2);
        }
        call (dispatcher, "transport.stop");
    }
}
