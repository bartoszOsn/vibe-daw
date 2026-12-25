// Vibe DAW patch (T-120), see cmake/Dependencies.cmake. Pasted in front of Tracktion's
// playback/graph/tracktion_EditNodeBuilder.cpp (hence no include guard); it is not #included anywhere.
//
// Plays a looped MIDI clip from one copy of its notes. Tracktion writes a clip's repeats out note by note, each one a
// ValueTree, whenever the clip or the graph changes: one note in a 0.0625-beat loop over 48 hours took 33 s and 4.3 GB
// (T-119 review). Here time and memory depend on the notes in the loop only.
//
// It behaves like Tracktion's MidiNode with the written-out notes: notes are cut at the loop end and at both edges of the
// clip, a note that already sounds where the clip or the playback starts is started there, and note-offs come 0.1 ms
// early. Times are seconds from the clip start at one tempo, like all loops of Vibe (docs/decisions/T-119.md).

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
        first = cut (whole, offset, numRepeats == 1 ? endOfLast : length);
        middle = cut (whole, 0.0, length);
        last = numRepeats == 1 ? first : cut (whole, 0.0, endOfLast);
    }

    bool isEmpty() const                                { return middle.getNumEvents() == 0; }
    int64_t getNumRepeats() const                       { return numRepeats; }
    double getStart (int64_t repeat) const              { return (double) repeat * length - offset; }

    juce::MidiMessageSequence& getEvents (int64_t repeat)
    {
        return repeat <= 0 ? first : (repeat >= numRepeats - 1 ? last : middle);
    }

    int64_t getRepeatAt (double time) const
    {
        return std::clamp ((int64_t) std::floor ((time + offset) / length), (int64_t) 0, numRepeats - 1);
    }

private:
    static constexpr double noteOffNudge = 0.0001; // as in MidiNote::getPlaybackTime()

    double length = 1.0, offset = 0.0;
    int64_t numRepeats = 1;
    juce::MidiMessageSequence first, middle, last; // times from the start of the repeat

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

    /** The notes of a whole repeat that sound between `from` and `to`, cut there. */
    static juce::MidiMessageSequence cut (const juce::MidiMessageSequence& whole, double from, double to)
    {
        juce::MidiMessageSequence sequence;

        for (const auto* event : whole)
            if (event->message.isNoteOn() && event->noteOffObject != nullptr)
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
    VibeLoopedMidiNode (VibeRepeatedMidi eventsToPlay, juce::Range<int> midiChannelNumbers, juce::Range<double> editTimeRange,
                        LiveClipLevel liveClipLevel, ProcessState& processStateToUse, EditItemID editItemIDToUse,
                        std::function<bool()> shouldBeMuted)
        : TracktionEngineNode (processStateToUse), repeats (std::move (eventsToPlay)), channelNumbers (midiChannelNumbers),
          editRange (editTimeRange), clipLevel (liveClipLevel), editItemID (editItemIDToUse),
          shouldBeMutedDelegate (std::move (shouldBeMuted)), wasMute (liveClipLevel.isMute())
    {
        controllerMessagesScratchBuffer.ensureStorageAllocated (32);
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
            shouldCreateMessagesForTime = findNodeWithID<VibeLoopedMidiNode> (*info.nodeGraphToReplace, nodeID) == nullptr
                                           && findNodeWithID<MidiNode> (*info.nodeGraphToReplace, nodeID) == nullptr;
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

        if (! getPlayHeadState().isContiguousWithPreviousBlock() || localTime.getStart() <= 0.00001 || shouldCreateMessagesForTime)
        {
            const auto repeat = repeats.getRepeatAt (localTime.getStart());
            MidiNodeHelpers::createMessagesForTime (pc.buffers.midi, repeats.getEvents (repeat),
                                                    localTime.getStart() - repeats.getStart (repeat), channelNumbers, clipLevel,
                                                    false, midiSourceID, controllerMessagesScratchBuffer);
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
    const juce::Range<int> channelNumbers;
    const juce::Range<double> editRange;
    LiveClipLevel clipLevel;
    const EditItemID editItemID;
    const std::function<bool()> shouldBeMutedDelegate;
    const MPESourceID midiSourceID = createUniqueMPESourceID();
    bool wasMute = false, shouldCreateMessagesForTime = false;
    juce::Array<juce::MidiMessage> controllerMessagesScratchBuffer;

    /** Adds the events in `localTime`. Notes do not start in the last `noteOnMargin` seconds of it. */
    void addEvents (MidiMessageArray& destination, juce::Range<double> localTime, double noteOnMargin)
    {
        const auto gain = clipLevel.getGain();

        // From the repeat before, so that rounding at the boundary cannot lose an event.
        for (auto repeat = std::max ((int64_t) 0, repeats.getRepeatAt (localTime.getStart()) - 1);
             repeat < repeats.getNumRepeats() && repeats.getStart (repeat) < localTime.getEnd(); ++repeat)
        {
            const auto start = repeats.getStart (repeat);
            const auto& events = repeats.getEvents (repeat);
            const auto numEvents = events.getNumEvents();

            // The first event that is not before the block.
            int index = 0;

            for (int count = numEvents; count > 0;)
            {
                const auto half = count / 2;

                if (start + events.getEventTime (index + half) < localTime.getStart())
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
                const auto time = start + message.getTimeStamp();

                if (time >= localTime.getEnd() - (message.isNoteOff() ? 0.0 : noteOnMargin))
                    return;

                auto m = message;
                m.multiplyVelocity (gain);
                destination.addMidiMessage (m, time - localTime.getStart(), midiSourceID);
            }
        }
    }

    void createNoteOffs (MidiMessageArray& destination, double time, double midiTimeOffset)
    {
        const auto repeat = repeats.getRepeatAt (time);
        MidiNodeHelpers::createNoteOffs (destination, repeats.getEvents (repeat), midiSourceID,
                                         time - repeats.getStart (repeat), midiTimeOffset, getPlayHead().isPlaying());
    }
};

/** Whether the graph plays this clip with a VibeLoopedMidiNode, for MidiNode::prepareToPlay(). */
bool vibeHasLoopedMidiNode (tracktion::graph::NodeGraph& graph, size_t nodeID)
{
    return findNodeWithID<VibeLoopedMidiNode> (graph, nodeID) != nullptr;
}

}} // namespace tracktion { inline namespace engine
