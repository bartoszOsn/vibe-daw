#include "vibe/model/LiveNotes.h"

#include "vibe/EngineHost.h"
#include "vibe/audio/LiveNoteInput.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace vibe::model
{
LiveNotes::LiveNotes (tracktion::Edit& editToPlay)
    : edit (editToPlay)
{
    if (auto* inputs = liveNoteInputs (edit.engine))
        inputs->add (edit);
}

LiveNotes::~LiveNotes()
{
    stopTimer();
    if (auto* inputs = liveNoteInputs (edit.engine))
        inputs->remove (edit);
}

bool LiveNotes::start (tracktion::AudioTrack& track, int pitch, int velocity, Owner owner, Kind kind, double seconds)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto* inputs = liveNoteInputs (edit.engine);
    if (inputs == nullptr || edit.engine.getDeviceManager().deviceManager.getCurrentAudioDevice() == nullptr ||
        !edit.shouldPlay())
        return false;

    // While the transport is stopped the track is only processed if the Edit has a playback context.
    edit.getTransport().ensureContextAllocated();
    const auto input = inputs->inputFor (edit, track.itemID);
    if (input == nullptr || edit.getTransport().getCurrentPlaybackContext() == nullptr)
        return false;

    const auto length = std::chrono::duration<double> (std::clamp (seconds, 0.0, maxSeconds));
    const auto end = Clock::now() + std::chrono::duration_cast<Clock::duration> (length);
    const auto same = std::find_if (
        notes.begin(), notes.end(), [&] (const Note& note)
        { return note.track == track.itemID && note.pitch == pitch && note.owner == owner && note.kind == kind; });
    if (same != notes.end())
        same->end = end;
    else
        notes.push_back ({track.itemID, pitch, owner, kind, end});

    input->noteOn (pitch, velocity);
    played = true;
    scheduleTimer();
    return true;
}

template <typename Predicate>
bool LiveNotes::release (Predicate&& ended)
{
    const auto firstEnded =
        std::stable_partition (notes.begin(), notes.end(), [&] (const Note& note) { return !ended (note); });
    const std::vector<Note> endedNotes (firstEnded, notes.end());
    notes.erase (firstEnded, notes.end());

    auto* inputs = liveNoteInputs (edit.engine);
    for (const auto& note : endedNotes)
    {
        const bool stillHeld = std::any_of (notes.begin(), notes.end(), [&] (const Note& other)
                                            { return other.track == note.track && other.pitch == note.pitch; });
        if (!stillHeld && inputs != nullptr)
            if (const auto input = inputs->inputFor (edit, note.track))
                input->noteOff (note.pitch);
    }
    scheduleTimer();
    return !endedNotes.empty();
}

bool LiveNotes::stop (std::string_view trackId, int pitch, Owner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD
    // By id, not through the track: it may have been deleted while the note sounded.
    const auto id = juce::String::fromUTF8 (trackId.data(), static_cast<int> (trackId.size()));
    return release ([&] (const Note& note)
                    { return note.owner == owner && note.pitch == pitch && note.track.toString() == id; });
}

void LiveNotes::releaseOwner (Owner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD
    release ([owner] (const Note& note) { return note.owner == owner; });
}

void LiveNotes::releaseExpired (Clock::time_point now)
{
    JUCE_ASSERT_MESSAGE_THREAD
    release ([now] (const Note& note) { return note.end <= now; });
}

void LiveNotes::scheduleTimer()
{
    if (notes.empty())
    {
        stopTimer();
        return;
    }
    const auto next =
        std::min_element (notes.begin(), notes.end(), [] (const Note& a, const Note& b) { return a.end < b.end; });
    const auto wait = std::chrono::duration<double, std::milli> (next->end - Clock::now()).count();
    startTimer (std::max (1, static_cast<int> (std::ceil (wait))));
}

void LiveNotes::timerCallback()
{
    releaseExpired();
}
} // namespace vibe::model
