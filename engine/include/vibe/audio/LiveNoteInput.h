#pragma once

#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>

namespace vibe::audio
{
/**
    The live notes of one track (T-125), handed from the message thread to the audio thread without locks.

    Not a queue but the wanted state of each of the 128 keys, one atomic per key: held or not, the velocity, and a count
    of its note-ons. The audio thread compares it with what it has sent to the instrument and sends the difference, so
    nothing can overflow, a note-off is never lost, and any number of key presses between two blocks costs the same.

    - A key pressed and released between two blocks still sounds: its note-off follows one block after its note-on.
    - A key pressed again (same or another velocity) while it sounds is released and struck again.
    - Several presses of one key between two blocks sound as one (the last velocity).
    - While the instrument does not run (bypassed, or its track is silenced by mute or solo, its own or a group's) it
   gets no MIDI, so note-ons are dropped and note-offs wait until it runs again.
    - Mute and solo end the notes that sound, also those still held: see trackSilenced().

    The state outlives the playback graph (the graph is rebuilt while notes sound).
*/
class LiveNoteInput final
{
public:
    static constexpr int numKeys = 128;

    LiveNoteInput() = default;
    LiveNoteInput (const LiveNoteInput&) = delete;
    LiveNoteInput& operator= (const LiveNoteInput&) = delete;

    /** Strikes a key (again, if it is held). pitch 0..127, velocity 1..127. Message thread. */
    void noteOn (int pitch, int velocity) noexcept;
    /** Releases a key; nothing if it is not held. Message thread. */
    void noteOff (int pitch) noexcept;
    /** True between noteOn() and noteOff() of the key. Message thread. */
    [[nodiscard]] bool isHeld (int pitch) const noexcept;

    /** Most messages one process() call adds. */
    static constexpr int maxMessagesPerBlock = 2 * numKeys;

    /** Adds the messages due at the start of this block to `midi` (channel 1, time 0). `instrumentActive`: the
        instrument processes this block (see above). Audio thread; does not allocate if `midi` has room for
        maxMessagesPerBlock more, and never locks, logs or does I/O. */
    void process (tracktion::MidiMessageArray& midi, bool instrumentActive) noexcept;

    /** Mute or solo silence the track in this block; call it before process(). Every note that sounds now gets a
        note-off as soon as the instrument runs again, also if its key is still held. Usually Tracktion's "all notes
        off" has ended it already and the note-off changes nothing; but Tracktion sends none if the graph was rebuilt
        before a block saw the mute, and the note would come back. Audio thread. */
    void trackSilenced() noexcept;

private:
    /** Layout of a key: bit 0 held, bits 1..7 velocity, bits 8..31 count of note-ons. */
    std::array<std::atomic<std::uint32_t>, numKeys> keys{};
    std::atomic<std::uint32_t> changes{0}; ///< +1 after every change of a key: an idle block reads only this

    static_assert (std::atomic<std::uint32_t>::is_always_lock_free);

    // Audio thread only.
    std::array<std::uint32_t, numKeys> struck{}; ///< count of note-ons seen
    std::array<bool, numKeys> sounding{};        ///< note-on sent, note-off not yet
    std::uint32_t seenChanges = 0;
    bool notesOffPending = false;
    bool endSounding = false; ///< the track was silenced: end every sounding note when the instrument runs again
};

/** The LiveNoteInputs of the open projects' tracks in one engine (T-125). An Edit takes part between add() and remove()
    (model::LiveNotes); other Edits (temporary ones) have no live notes. Message thread. */
class LiveNoteInputs final
{
public:
    void add (const tracktion::Edit& edit);
    void remove (const tracktion::Edit& edit);

    /** The track's input, created on first use; nullptr for an Edit that takes no part. */
    [[nodiscard]] std::shared_ptr<LiveNoteInput> inputFor (const tracktion::Edit& edit, tracktion::EditItemID trackId);

private:
    std::map<const tracktion::Edit*, std::map<tracktion::EditItemID, std::shared_ptr<LiveNoteInput>>> edits;
};

/** A graph node that passes its input through and adds the messages of `notes` to its MIDI. It sits in front of the
    track's plugins, after the clips and live inputs, so live notes reach the instrument and never an input device
   (which is what records). `instrument` is the plugin that plays them; `trackPlays`, called on the audio thread in
    every block, tells whether mute and solo let the track's plugins run. */
[[nodiscard]] std::unique_ptr<tracktion::graph::Node> makeLiveNoteNode (std::unique_ptr<tracktion::graph::Node> input,
                                                                        std::shared_ptr<LiveNoteInput> notes,
                                                                        tracktion::Plugin::Ptr instrument,
                                                                        std::function<bool()> trackPlays);
} // namespace vibe::audio
