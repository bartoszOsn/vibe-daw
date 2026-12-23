#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::model
{
/**
    Notes played live on a track's instrument by clients (T-125): the piano roll keyboard, sample and drum pad previews,
    agents.

    They go straight into the track's instrument and effects (audio::LiveNoteInput), past every input device, so they
    are never recorded, and they change nothing in the Edit: no undo step, no unsaved change.

    Every note belongs to the client that started it and has an end time, at the latest maxSeconds after its start. A
    key sounds until the last note on it has ended, so a client releasing a key does not cut another client's note.
    Per client, track and key there is at most one held note and one fixed-length note; starting it again strikes the
   key again and restarts its time.

    The first live note of a stopped project allocates its playback context (as playback does); it stays allocated, so
    that release and effect tails ring out. From then on TrackInputSync does not free it either when the last track
    input goes (see hasPlayed()). An offline render still frees it, which ends the sound.

    Message thread only. Owned by Project; destroyed before the Edit.
*/
class LiveNotes final : private juce::Timer
{
public:
    using Clock = std::chrono::steady_clock;
    /** Who started a note: commands::CommandContext::caller(). */
    using Owner = std::uint64_t;

    /** The longest any note sounds without being started again. */
    static constexpr double maxSeconds = 30.0;

    explicit LiveNotes (tracktion::Edit& edit);
    ~LiveNotes() override;

    LiveNotes (const LiveNotes&) = delete;
    LiveNotes& operator= (const LiveNotes&) = delete;

    enum class Kind
    {
        held,       ///< until stop() or the time limit
        fixedLength ///< for the given time
    };

    /** Plays a note on the track (which has an instrument) for at most `seconds`. False if there is no audio device to
        play it on. */
    [[nodiscard]] bool start (tracktion::AudioTrack& track, int pitch, int velocity, Owner owner, Kind kind,
                              double seconds);

    /** Ends the owner's notes (of both kinds) on this key. False if it had none, also for an unknown track. */
    bool stop (std::string_view trackId, int pitch, Owner owner);

    /** Ends all notes of the owner (its connection closed). */
    void releaseOwner (Owner owner);

    /** Ends the notes whose time is up at `now`. The timer calls it; tests may too. */
    void releaseExpired (Clock::time_point now = Clock::now());

    /** Notes that have not ended (sounding keys may be fewer: two clients can hold the same key). */
    [[nodiscard]] std::size_t count() const noexcept { return notes.size(); }

    /** True once a live note was started: the playback context is in use for live notes and their tails. */
    [[nodiscard]] bool hasPlayed() const noexcept { return played; }

private:
    struct Note
    {
        tracktion::EditItemID track;
        int pitch = 0;
        Owner owner = 0;
        Kind kind = Kind::held;
        Clock::time_point end;
    };

    /** Removes the notes for which `ended (note)` is true and releases the keys nothing holds any more. */
    template <typename Predicate>
    bool release (Predicate&& ended);
    void scheduleTimer();
    void timerCallback() override;

    tracktion::Edit& edit;
    std::vector<Note> notes;
    bool played = false;
};
} // namespace vibe::model
