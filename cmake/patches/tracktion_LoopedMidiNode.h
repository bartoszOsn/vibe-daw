// Vibe DAW patch (T-120), see cmake/Dependencies.cmake. Pasted in front of Tracktion's
// playback/graph/tracktion_EditNodeBuilder.cpp (hence no include guard); it is not #included anywhere.
//
// Plays a looped MIDI clip from one copy of its notes. Tracktion writes a clip's repeats out note by note, each one a
// ValueTree, whenever the clip or the graph changes: one note in a 0.0625-beat loop over 48 hours took 33 s and 4.3 GB
// (T-119 review). Here time and memory depend on the notes in the loop only.
//
// Notes end at the loop end and at the clip end. A clip that starts in the middle of a repeat behaves as in Ableton Live
// (ADR T-120-1): a note that began before the clip start is silent until the loop comes round to its start again.
// Playback that starts inside the clip does start the notes that sound there, if they began in the clip.
//
// Otherwise it plays what Tracktion's MidiNode plays from the written-out notes, note-offs 0.1 ms early included. These
// differences are deliberate, do not "correct" them:
// - A block that begins up to 10 us after the clip start does not start the notes again (see process()).
// - In the last sample of a transport loop a note-on is held back, but the note-offs after it are sent (see addEvents()).
// - Every event is 10 ns late (see below).
// Times are seconds from the clip start at one tempo, like all loops of Vibe (docs/decisions/T-119.md).
//
// The time of an event is a sum (repeat + place in the repeat) and can be a rounding step off, while notes often begin
// exactly where a block does. So getEventTime() is the only place that calculates it, every decision (already sounding,
// in this block, still sounding at the end) compares its result, and it is a little late: a note within rounding of a
// block edge belongs to the block that starts there.

namespace tracktion { inline namespace engine
{

/** The events of a looped clip. Repeat n begins at n * length - offset; the first and the last one can be cut. */
class VibeRepeatedMidi
{
public:
    /** True if the clip can be played this way: Vibe's clips have notes only, without groove, quantisation or MPE. */
    static bool canPlay (MidiClip& clip)
    {
        auto& sequence = clip.getSequence();
        return clip.isLooping() && ! clip.getMPEMode() && sequence.getControllerEvents().isEmpty()
                && sequence.getSysexEvents().isEmpty() && ! clip.getQuantisation().isEnabled()
                && clip.getGrooveTemplate().isEmpty() && clip.getSelectedEvents() == nullptr;
    }

    explicit VibeRepeatedMidi (MidiClip& clip)
    {
        const auto position = clip.getPosition();
        const auto secondsPerBeat = 1.0 / clip.edit.tempoSequence.getBeatsPerSecondAt (position.getStart());
        length = clip.getLoopLengthBeats().inBeats() * secondsPerBeat;
        offset = std::fmod (position.getOffset().inSeconds(), length);

        if (offset < 0.0)
            offset += length;

        const auto end = offset + position.getLength().inSeconds(); // of the clip, from the start of the first repeat
        numRepeats = std::max ((int64_t) 1, (int64_t) std::ceil (end / length - 1.0e-9));
        const auto endOfLast = std::min (length, end - (double) (numRepeats - 1) * length);

        const auto whole = createWholeRepeat (clip, secondsPerBeat);
        const auto endOfFirst = numRepeats == 1 ? endOfLast : length;
        // As in splitMidiClip(): a note within 1e-6 beats of the clip start begins there.
        const auto firstStart = offset - 1.0e-6 * secondsPerBeat;
        first = cut (whole, offset, endOfFirst, [=] (double start) { return start >= firstStart; });
        silencedInFirst = cut (whole, offset, endOfFirst, [=] (double start) { return start < firstStart; });
        middle = cut (whole, 0.0, length);
        last = numRepeats == 1 ? first : cut (whole, 0.0, endOfLast);
    }

    bool isEmpty() const                                { return middle.getNumEvents() == 0; }
    int64_t getNumRepeats() const                       { return numRepeats; }
    double getStart (int64_t repeat) const              { return (double) repeat * length - offset; }

    double getEventTime (int64_t repeat, const juce::MidiMessage& event) const
    {
        return getStart (repeat) + event.getTimeStamp() + lateness;
    }

    const juce::MidiMessageSequence& getEvents (int64_t repeat) const
    {
        return repeat <= 0 ? first : (repeat >= numRepeats - 1 ? last : middle);
    }

    /** The rest of the notes that began before the clip start. They are not played. */
    const juce::MidiMessageSequence& getSilencedInFirstRepeat() const   { return silencedInFirst; }

    /** True if both keep the same notes silent, at the same time from the clip start. */
    bool silencesTheSameAs (const VibeRepeatedMidi& other) const
    {
        const auto& a = silencedInFirst;
        const auto& b = other.silencedInFirst;

        if (offset != other.offset || a.getNumEvents() != b.getNumEvents())
            return false;

        for (int i = 0; i < a.getNumEvents(); ++i)
        {
            const auto& m1 = a.getEventPointer (i)->message;
            const auto& m2 = b.getEventPointer (i)->message;

            if (m1.getTimeStamp() != m2.getTimeStamp() || m1.isNoteOn() != m2.isNoteOn()
                 || m1.getNoteNumber() != m2.getNoteNumber() || m1.getChannel() != m2.getChannel())
                return false;
        }

        return true;
    }

    /** When the clip starts, for comparisons with block edges: as late as the events are. */
    static double getClipStart()                                        { return lateness; }

    int64_t getRepeatAt (double time) const
    {
        return std::clamp ((int64_t) std::floor ((time + offset) / length), (int64_t) 0, numRepeats - 1);
    }

private:
    static constexpr double noteOffNudge = 0.0001; // as in MidiNote::getPlaybackTime()
    static constexpr double lateness = 1.0e-8;     // more than any rounding error, far less than a sample

    double length = 1.0, offset = 0.0;
    int64_t numRepeats = 1;
    juce::MidiMessageSequence first, silencedInFirst, middle, last; // times from the start of the repeat

    static void addNote (juce::MidiMessageSequence& sequence, const juce::MidiMessage& on, const juce::MidiMessage& off,
                         double start, double end)
    {
        if (end > start)
        {
            sequence.addEvent (on.withTimeStamp (start));
            sequence.addEvent (off.withTimeStamp (end));
        }
    }

    juce::MidiMessageSequence createWholeRepeat (MidiClip& clip, double secondsPerBeat) const
    {
        const auto channel = clip.getSequence().getMidiChannel().getChannelNumber();
        const auto loopStart = clip.getLoopStartBeats(), loopEnd = loopStart + clip.getLoopLengthBeats();
        const auto secondsAt = [&] (BeatPosition beat)
        {
            return beat >= loopEnd ? length : std::max (0.0, (beat - loopStart).inBeats() * secondsPerBeat);
        };

        juce::MidiMessageSequence sequence;
        const auto& notes = clip.getSequence().getNotes(); // by start

        for (int i = 0; i < notes.size(); ++i)
        {
            const auto& note = *notes.getUnchecked (i);

            if (note.getStartBeat() >= loopEnd)
                break;

            if (note.isMute() || note.getEndBeat() <= loopStart || note.getLengthBeats() <= BeatDuration::fromBeats (0.00001))
                continue;

            // A note ends where the next one of the same pitch begins.
            const auto start = secondsAt (note.getStartBeat());
            auto end = secondsAt (note.getEndBeat()) - noteOffNudge;

            for (int j = i + 1; j < notes.size(); ++j)
            {
                const auto& next = *notes.getUnchecked (j);

                if (next.getStartBeat() >= note.getEndBeat())
                    break;

                if (next.getNoteNumber() == note.getNoteNumber() && ! next.isMute())
                {
                    end = std::min (end, secondsAt (next.getStartBeat()));
                    break;
                }
            }

            addNote (sequence, juce::MidiMessage::noteOn (channel, note.getNoteNumber(), (juce::uint8) note.getVelocity()),
                     juce::MidiMessage::noteOff (channel, note.getNoteNumber()), start, end);
        }

        sequence.updateMatchedPairs();
        return sequence;
    }

    static bool anyStart (double)                       { return true; }

    /** The notes of a whole repeat that sound between `from` and `to`, cut there; only those whose start is wanted. */
    template <typename IsStartWanted = bool (*) (double)>
    static juce::MidiMessageSequence cut (const juce::MidiMessageSequence& whole, double from, double to,
                                          IsStartWanted&& isStartWanted = anyStart)
    {
        juce::MidiMessageSequence sequence;

        for (const auto* event : whole)
            if (event->message.isNoteOn() && event->noteOffObject != nullptr
                 && isStartWanted (event->message.getTimeStamp()))
                addNote (sequence, event->message, event->noteOffObject->message,
                         std::max (from, event->message.getTimeStamp()),
                         std::min (to - noteOffNudge, event->noteOffObject->message.getTimeStamp()));

        sequence.updateMatchedPairs();
        return sequence;
    }
};

//==============================================================================
/** MidiNode for a VibeRepeatedMidi. */
class VibeLoopedMidiNode final  : public tracktion::graph::Node,
                                  public TracktionEngineNode
{
public:
    VibeLoopedMidiNode (VibeRepeatedMidi eventsToPlay, juce::Range<double> editTimeRange, LiveClipLevel liveClipLevel,
                        ProcessState& processStateToUse, EditItemID editItemIDToUse,
                        std::function<bool()> shouldBeMuted)
        : TracktionEngineNode (processStateToUse), repeats (std::move (eventsToPlay)),
          editRange (editTimeRange), clipLevel (liveClipLevel), editItemID (editItemIDToUse),
          shouldBeMutedDelegate (std::move (shouldBeMuted)), wasMute (liveClipLevel.isMute())
    {
    }

    tracktion::graph::NodeProperties getNodeProperties() override
    {
        tracktion::graph::NodeProperties props;
        props.hasMidi = true;
        props.nodeID = (size_t) editItemID.getRawID();
        return props;
    }

    void prepareToPlay (const tracktion::graph::PlaybackInitialisationInfo& info) override
    {
        if (info.nodeGraphToReplace != nullptr)
        {
            const auto nodeID = getNodeProperties().nodeID;
            const auto* replaced = findNodeWithID<VibeLoopedMidiNode> (*info.nodeGraphToReplace, nodeID);
            shouldCreateMessagesForTime = replaced == nullptr
                                           && findNodeWithID<MidiNode> (*info.nodeGraphToReplace, nodeID) == nullptr;

            // Not after every rebuild: if this clip plays what it did, a note of these pitches comes from elsewhere (live).
            // The replaced node may not have run yet. If it runs just now, the note-offs are sent twice, which is harmless.
            shouldEndSilencedNotes = replaced == nullptr || replaced->shouldEndSilencedNotes
                                      || replaced->editRange.getStart() != editRange.getStart()
                                      || ! replaced->repeats.silencesTheSameAs (repeats);
        }
    }

    bool isReadyToProcess() override    { return true; }

    void process (ProcessContext& pc) override
    {
        SCOPED_REALTIME_CHECK

        if (getTimelineSampleRange().isEmpty() || (shouldBeMutedDelegate && shouldBeMutedDelegate()))
            return;

        const auto blockTime = getEditTimeRange();
        const juce::Range<double> blockRange (blockTime.getStart().inSeconds(), blockTime.getEnd().inSeconds());

        if (blockRange.isEmpty() || blockRange.getEnd() <= editRange.getStart() || blockRange.getStart() >= editRange.getEnd()
             || repeats.isEmpty())
            return;

        const auto localTime = blockRange - editRange.getStart();
        const bool isLastBlockOfLoop = getPlayHeadState().isLastBlockOfLoop();

        if (clipLevel.isMute())
        {
            if (! std::exchange (wasMute, true))
                createNoteOffs (pc.buffers.midi, localTime.getStart(), {});

            return;
        }

        wasMute = false;

        if (shouldEndSilencedNotes && localTime.getEnd() > VibeRepeatedMidi::getClipStart())
        {
            shouldEndSilencedNotes = false;
            endSilencedNotes (pc.buffers.midi, localTime.getStart());
        }

        // MidiNode also does this in a block that begins up to 10 us after the clip start. The block before has then played
        // the notes at the clip start already, and they would start twice.
        if (! getPlayHeadState().isContiguousWithPreviousBlock() || shouldCreateMessagesForTime)
        {
            startSoundingNotes (pc.buffers.midi, localTime.getStart());
            shouldCreateMessagesForTime = false;
        }

        addEvents (pc.buffers.midi, localTime,
                   isLastBlockOfLoop ? blockRange.getLength() / pc.numSamples : 0.0);

        // Nudged back: see MidiNode::processSection().
        if (isLastBlockOfLoop)
            createNoteOffs (pc.buffers.midi, localTime.getEnd(), localTime.getLength() - 0.00001);
    }

private:
    VibeRepeatedMidi repeats;
    const juce::Range<double> editRange;
    LiveClipLevel clipLevel;
    const EditItemID editItemID;
    const std::function<bool()> shouldBeMutedDelegate;
    const MPESourceID midiSourceID = createUniqueMPESourceID();
    bool wasMute = false, shouldCreateMessagesForTime = false;
    std::atomic<bool> shouldEndSilencedNotes { false }; // the node that replaces this one reads it on the message thread

    /** Ends the notes that an edit during playback (a split, a new clip start) has silenced while they sounded: neither
        part of the clip has their note-off after `time`. In a block that begins before the clip they end at the clip
        start, as the clip before may play them up to there. */
    void endSilencedNotes (MidiMessageArray& destination, double time)
    {
        const auto delay = std::max (0.0, VibeRepeatedMidi::getClipStart() - time);

        if (repeats.getRepeatAt (time) == 0)
            for (const auto* event : repeats.getSilencedInFirstRepeat())
                if (event->message.isNoteOff() && repeats.getEventTime (0, event->message) >= time)
                    destination.addMidiMessage (event->message, delay, midiSourceID);
    }

    /** Starts the notes that began before `time` and go on after it, like MidiNodeHelpers::createMessagesForTime(). */
    void startSoundingNotes (MidiMessageArray& destination, double time)
    {
        const auto repeat = repeats.getRepeatAt (time);

        for (const auto* event : repeats.getEvents (repeat))
        {
            if (! event->message.isNoteOn() || event->noteOffObject == nullptr)
                continue;

            if (repeats.getEventTime (repeat, event->message) >= time)
                break;

            // Not the very last bit of a note.
            if (repeats.getEventTime (repeat, event->noteOffObject->message) > time + 0.0001)
            {
                auto m = event->message;
                m.multiplyVelocity (clipLevel.getGain());
                destination.addMidiMessage (m, 0.0001, midiSourceID);
            }
        }
    }

    /** Adds the events in `localTime`. Notes do not start in the last `noteOnMargin` seconds of it. */
    void addEvents (MidiMessageArray& destination, juce::Range<double> localTime, double noteOnMargin)
    {
        const auto gain = clipLevel.getGain();

        // From the repeat before, so that rounding at the boundary cannot lose an event.
        for (auto repeat = std::max ((int64_t) 0, repeats.getRepeatAt (localTime.getStart()) - 1);
             repeat < repeats.getNumRepeats() && repeats.getStart (repeat) < localTime.getEnd(); ++repeat)
        {
            const auto& events = repeats.getEvents (repeat);
            const auto numEvents = events.getNumEvents();

            // The first event that is not before the block.
            int index = 0;

            for (int count = numEvents; count > 0;)
            {
                const auto half = count / 2;

                if (repeats.getEventTime (repeat, events.getEventPointer (index + half)->message) < localTime.getStart())
                {
                    index += half + 1;
                    count -= half + 1;
                }
                else
                {
                    count = half;
                }
            }

            for (; index < numEvents; ++index)
            {
                const auto& message = events.getEventPointer (index)->message;
                const auto time = repeats.getEventTime (repeat, message);

                if (time >= localTime.getEnd())
                    return;

                if (message.isNoteOn() && time >= localTime.getEnd() - noteOnMargin)
                    continue; // MidiNode stops here, and loses a note-off that follows: that note would never end

                auto m = message;
                m.multiplyVelocity (gain);
                destination.addMidiMessage (m, time - localTime.getStart(), midiSourceID);
            }
        }
    }

    /** Ends the notes that sound at `time`, like MidiNodeHelpers::createNoteOffs(). */
    void createNoteOffs (MidiMessageArray& destination, double time, double midiTimeOffset)
    {
        const auto repeat = repeats.getRepeatAt (time);
        int channel = 0; // all notes of a clip have the same one

        for (const auto* event : repeats.getEvents (repeat))
        {
            if (! event->message.isNoteOn())
                continue;

            channel = event->message.getChannel();

            if (event->noteOffObject != nullptr && repeats.getEventTime (repeat, event->message) < time
                 && repeats.getEventTime (repeat, event->noteOffObject->message) >= time)
                destination.addMidiMessage (event->noteOffObject->message, midiTimeOffset, midiSourceID);
        }

        if (channel == 0)
            return;

        destination.addMidiMessage (juce::MidiMessage::controllerEvent (channel, 66 /* sostenuto off */, 0), midiTimeOffset, midiSourceID);
        destination.addMidiMessage (juce::MidiMessage::controllerEvent (channel, 64 /* sustain off */, 0), midiTimeOffset, midiSourceID);

        if (! getPlayHead().isPlaying())
            destination.addMidiMessage (juce::MidiMessage::allNotesOff (channel), midiTimeOffset, midiSourceID);
    }
};

/** Whether the graph plays this clip with a VibeLoopedMidiNode, for MidiNode::prepareToPlay(). */
bool vibeHasLoopedMidiNode (tracktion::graph::NodeGraph& graph, size_t nodeID)
{
    return findNodeWithID<VibeLoopedMidiNode> (graph, nodeID) != nullptr;
}

}} // namespace tracktion { inline namespace engine
