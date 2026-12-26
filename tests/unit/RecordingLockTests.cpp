// T-233: the end of a recording and the audio thread never wait for each other.
//
// The recording contexts of an input are guarded by a std::shared_mutex. In every block the audio thread asks each
// input whether it mutes the track (TrackMuteState::isBeingPlayed()). Unpatched, Tracktion took the mutex shared twice
// for that, one inside the other. If the message thread wanted it exclusively in between, to end the take, Windows let
// the second shared lock wait behind it, for good (see cmake/Dependencies.cmake and docs/decisions/T-233.md).

#include "support/NestedSharedLocks.h"
#include "support/ResponsivenessRig.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using nlohmann::json;
using vibe::test::Clock;
using vibe::test::Rig;

namespace
{
std::string armedTrack (Rig& rig, const std::string& kind)
{
    const auto track = rig.track (kind);
    if (kind == "audio")
        rig.run ("track.setInput", {{"trackId", track}, {"audioChannels", json::array ({"Test In 1"})}});
    else
        rig.run ("track.setInput",
                 {{"trackId", track}, {"midiInput", vibe::audio::testMidiInputDeviceId().toStdString()}});
    rig.run ("track.setArmed", {{"trackId", track}, {"armed", true}});
    return track;
}

/** A deadlock cannot be undone: ends the process with a message, long before the test's time limit. */
class Watchdog final
{
public:
    explicit Watchdog (std::chrono::seconds limit)
        : thread (
              [this, deadline = Clock::now() + limit]
              {
                  while (!done)
                  {
                      if (Clock::now() > deadline)
                      {
                          std::fputs ("T-233: the message thread and the other thread wait for each other\n", stderr);
                          std::fflush (stderr);
                          std::_Exit (1);
                      }
                      std::this_thread::sleep_for (std::chrono::milliseconds (20));
                  }
              })
    {
    }
    ~Watchdog()
    {
        done = true;
        thread.join();
    }
    Watchdog (const Watchdog&) = delete;
    Watchdog& operator= (const Watchdog&) = delete;

private:
    std::atomic<bool> done{false};
    std::thread thread;
};
} // namespace

TEST_CASE ("T-233 AC2 asking whether a recording mutes a track never blocks the end of a take",
           "[recording][transport][testdevices]")
{
    Rig rig;
    const auto trackId = armedTrack (rig, "audio");
    rig.run ("transport.record");
    REQUIRE (rig.pumpUntil ([&] { return rig.position() > 0.2; }));

    auto& edit = rig.dispatcher.context().project()->edit();
    const auto* const track = vibe::model::findAudioTrack (edit, trackId);
    REQUIRE (track != nullptr);
    tracktion::InputDeviceInstance* input = nullptr;
    for (auto* const instance : edit.getAllInputDevices())
        if (instance->isRecording (track->itemID))
            input = instance;
    REQUIRE (input != nullptr);

    {
        const Watchdog watchdog (std::chrono::seconds (30));
        std::atomic<bool> stop{false};
        std::atomic<int> asked{0};
        // What the audio thread does once per block, without a pause.
        std::thread asking (
            [&]
            {
                while (!stop)
                {
                    (void)input->shouldTrackContentsBeMuted (*track);
                    ++asked;
                }
            });
        // What the end of a take does, for a track that does not record: this one goes on.
        tracktion::InputDeviceInstance::StopRecordingParameters nothing;
        nothing.targetsToStop = {tracktion::EditItemID::fromRawID (0x7fffffff)};
        int ended = 0;
        for (const auto end = Clock::now() + std::chrono::seconds (2);
             Clock::now() < end || asked <= 1000 || ended <= 1000; ++ended)
        {
            // Windows' locks are not fair: without a pause this thread can keep the other one out for seconds.
            if (ended % 100 == 0)
                for (const int before = asked; asked == before;)
                    std::this_thread::yield();
            (void)input->stopRecording (nothing);
        }
        stop = true;
        asking.join();
        CHECK (asked > 1000);
        CHECK (ended > 1000);
    }

    CHECK (input->isRecording (track->itemID));
    rig.run ("transport.stop");
    CHECK_FALSE (rig.run ("transport.get").at ("recording").at ("active").get<bool>());
}

#if defined(__linux__)
TEST_CASE ("T-233 AC2 no thread takes a shared lock twice while audio and MIDI are recorded",
           "[recording][transport][testdevices]")
{
    Rig rig;
    (void)armedTrack (rig, "audio");
    (void)armedTrack (rig, "midi");

    const vibe::test::NestedSharedLockCounter locks;
    rig.run ("transport.record");
    REQUIRE (rig.pumpUntil ([&] { return rig.position() > 0.5; }));
    rig.run ("transport.stop");
    CHECK (locks.sharedLocks() > 100);
    CHECK (locks.count() == 0);
}
#endif
