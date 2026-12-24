#include "vibe/audio/LiveNoteInput.h"

#include <utility>

namespace vibe::audio
{
namespace
{
constexpr std::uint32_t heldBit = 1u;
constexpr std::uint32_t velocityShift = 1u;
constexpr std::uint32_t countShift = 8u;
constexpr int midiChannel = 1;
} // namespace

void LiveNoteInput::noteOn (int pitch, int velocity) noexcept
{
    jassert (pitch >= 0 && pitch < numKeys && velocity >= 1 && velocity <= 127);
    auto& key = keys[static_cast<std::size_t> (pitch)];
    const auto count = (key.load (std::memory_order_relaxed) >> countShift) + 1u; // wraps with the shift below
    key.store ((count << countShift) | (static_cast<std::uint32_t> (velocity) << velocityShift) | heldBit,
               std::memory_order_relaxed);
    changes.fetch_add (1, std::memory_order_release);
}

void LiveNoteInput::noteOff (int pitch) noexcept
{
    jassert (pitch >= 0 && pitch < numKeys);
    auto& key = keys[static_cast<std::size_t> (pitch)];
    const auto state = key.load (std::memory_order_relaxed);
    if ((state & heldBit) == 0)
        return;
    key.store (state & ~heldBit, std::memory_order_relaxed);
    changes.fetch_add (1, std::memory_order_release);
}

bool LiveNoteInput::isHeld (int pitch) const noexcept
{
    return (keys[static_cast<std::size_t> (pitch)].load (std::memory_order_relaxed) & heldBit) != 0;
}

void LiveNoteInput::trackSilenced() noexcept
{
    endSounding = true;
}

void LiveNoteInput::process (tracktion::MidiMessageArray& midi, bool instrumentActive) noexcept
{
    const auto latest = changes.load (std::memory_order_acquire);
    if (latest == seenChanges && !((notesOffPending || endSounding) && instrumentActive))
        return;
    seenChanges = latest;
    notesOffPending = false;
    const bool endHeldNotes = instrumentActive && std::exchange (endSounding, false);

    for (std::size_t i = 0; i < keys.size(); ++i)
    {
        const auto key = keys[i].load (std::memory_order_relaxed);
        const auto count = key >> countShift;
        const bool held = (key & heldBit) != 0;
        const bool newlyStruck = count != struck[i];
        struck[i] = count;

        if (!instrumentActive)
        {
            notesOffPending = notesOffPending || (sounding[i] && !held);
            continue;
        }

        const auto pitch = static_cast<int> (i);
        if (sounding[i] && (newlyStruck || !held || endHeldNotes))
        {
            midi.addMidiMessage (juce::MidiMessage::noteOff (midiChannel, pitch), 0.0, {});
            sounding[i] = false;
        }
        if (newlyStruck)
        {
            const auto velocity = static_cast<juce::uint8> ((key >> velocityShift) & 0x7fu);
            midi.addMidiMessage (juce::MidiMessage::noteOn (midiChannel, pitch, velocity), 0.0, {});
            sounding[i] = true;
            notesOffPending = notesOffPending || !held; // released already: its note-off goes into the next block
        }
    }
}

void LiveNoteInputs::add (const tracktion::Edit& edit)
{
    JUCE_ASSERT_MESSAGE_THREAD
    edits.try_emplace (&edit);
}

void LiveNoteInputs::remove (const tracktion::Edit& edit)
{
    JUCE_ASSERT_MESSAGE_THREAD
    edits.erase (&edit);
}

std::shared_ptr<LiveNoteInput> LiveNoteInputs::inputFor (const tracktion::Edit& edit, tracktion::EditItemID trackId)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto entry = edits.find (&edit);
    if (entry == edits.end())
        return nullptr;
    auto& input = entry->second[trackId];
    if (input == nullptr)
        input = std::make_shared<LiveNoteInput>();
    return input;
}

namespace
{
class LiveNoteNode final : public tracktion::graph::Node
{
public:
    LiveNoteNode (std::unique_ptr<tracktion::graph::Node> inputNode, std::shared_ptr<LiveNoteInput> notesToPlay,
                  tracktion::Plugin::Ptr instrumentToPlay, std::function<bool()> trackPlaysNow)
        : input (std::move (inputNode))
        , notes (std::move (notesToPlay))
        , instrument (std::move (instrumentToPlay))
        , trackPlays (std::move (trackPlaysNow))
    {
        setOptimisations ({tracktion::graph::ClearBuffers::no, tracktion::graph::AllocateAudioBuffer::no});
        reservedBuffer.reserve (LiveNoteInput::maxMessagesPerBlock + roomForOtherMessages);
    }

    tracktion::graph::NodeProperties getNodeProperties() override
    {
        auto props = input->getNodeProperties();
        props.hasMidi = true;
        if (props.nodeID != 0)
            tracktion::hash_combine (props.nodeID, static_cast<std::size_t> (0x5649424c4e4f5445ull)); // "VIBLNOTE"
        return props;
    }

    std::vector<tracktion::graph::Node*> getDirectInputNodes() override { return {input.get()}; }
    bool isReadyToProcess() override { return input->hasProcessed(); }
    void prepareToPlay (const tracktion::graph::PlaybackInitialisationInfo&) override {}

    void process (ProcessContext& pc) override
    {
        auto source = input->getProcessedOutput();
        jassert (pc.buffers.audio.getSize() == source.audio.getSize());
        setAudioOutput (input.get(), source.audio);

        // Tracktion gives a node's MIDI buffer no room before playback: it gets ours (reserved on the message thread)
        // in the first block and keeps it, because the source is copied, not swapped.
        auto& midi = pc.buffers.midi;
        if (!std::exchange (bufferInstalled, true))
            midi.swapWith (reservedBuffer);
        midi.clear();
        // The live notes are due at time 0, so they go first.
        // In the block in which the track is silenced its plugins still run once, for "all notes off": a note-on that
        // got in there would hang, because no later message reaches the instrument.
        const bool plays = trackPlays();
        if (!plays)
            notes->trackSilenced();
        notes->process (midi, plays && instrument->isEnabled());
        midi.mergeFrom (source.midi);
    }

private:
    static constexpr int roomForOtherMessages = 256; ///< clips and live inputs, per block

    std::unique_ptr<tracktion::graph::Node> input;
    std::shared_ptr<LiveNoteInput> notes;
    tracktion::Plugin::Ptr instrument;
    std::function<bool()> trackPlays;
    tracktion::MidiMessageArray reservedBuffer;
    bool bufferInstalled = false;
};
} // namespace

std::unique_ptr<tracktion::graph::Node> makeLiveNoteNode (std::unique_ptr<tracktion::graph::Node> input,
                                                          std::shared_ptr<LiveNoteInput> notes,
                                                          tracktion::Plugin::Ptr instrument,
                                                          std::function<bool()> trackPlays)
{
    if (input == nullptr || notes == nullptr || instrument == nullptr || trackPlays == nullptr)
        return input;
    return std::make_unique<LiveNoteNode> (std::move (input), std::move (notes), std::move (instrument),
                                           std::move (trackPlays));
}
} // namespace vibe::audio
