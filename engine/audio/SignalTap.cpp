#include "vibe/audio/SignalTap.h"

#include <algorithm>
#include <utility>

namespace vibe::audio
{
void SignalTap::write (Channel channel, const float* source) noexcept
{
    auto* const buffer = buffers[channel].data();
    if (source == nullptr)
    {
        std::fill_n (buffer + region.start1, region.size1, 0.0f);
        std::fill_n (buffer + region.start2, region.size2, 0.0f);
        return;
    }
    std::copy_n (source, region.size1, buffer + region.start1);
    std::copy_n (source + region.size1, region.size2, buffer + region.start2);
}

void SignalTap::captureInput (const float* left, const float* right, int numSamples) noexcept
{
    inputCaptured = false;
    if (!hasInput() || !active.load (std::memory_order_acquire))
        return;
    fifo.prepareToWrite (numSamples, region.start1, region.size1, region.start2, region.size2);
    write (inputLeft, left);
    write (inputRight, right);
    inputCaptured = true;
}

void SignalTap::captureOutput (const float* left, const float* right, int numSamples, double sampleRate) noexcept
{
    const bool hadInput = std::exchange (inputCaptured, false);
    if (!active.load (std::memory_order_acquire))
        return;
    if (!hasInput())
        fifo.prepareToWrite (numSamples, region.start1, region.size1, region.start2, region.size2);
    else if (!hadInput)
        return; // the tap was started between the two sides of this block
    jassert (region.size1 + region.size2 <= numSamples);
    write (outputLeft, left);
    write (outputRight, right);
    rate.store (sampleRate, std::memory_order_relaxed);
    fifo.finishedWrite (region.size1 + region.size2);
}

void SignalTap::start()
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (isActive())
        return;
    for (std::size_t channel = 0; channel < (hasInput() ? numChannels : 2); ++channel)
        buffers[channel].resize (static_cast<std::size_t> (capacityFrames)); // nothing to do after the first time
    fifo.finishedRead (fifo.getNumReady());
    active.store (true, std::memory_order_release);
}

void SignalTap::stop() noexcept
{
    active.store (false, std::memory_order_release);
}

int SignalTap::read (std::array<std::vector<float>, numChannels>& destination)
{
    JUCE_ASSERT_MESSAGE_THREAD
    int start1 = 0;
    int size1 = 0;
    int start2 = 0;
    int size2 = 0;
    fifo.prepareToRead (fifo.getNumReady(), start1, size1, start2, size2);
    if (size1 + size2 == 0)
        return 0;
    for (std::size_t channel = 0; channel < (hasInput() ? numChannels : 2); ++channel)
    {
        const auto begin = buffers[channel].cbegin();
        auto& target = destination[channel];
        target.insert (target.end(), begin + start1, begin + start1 + size1);
        target.insert (target.end(), begin + start2, begin + start2 + size2);
    }
    fifo.finishedRead (size1 + size2);
    return size1 + size2;
}

//==============================================================================
void DeviceTaps::add (const tracktion::Edit& edit)
{
    JUCE_ASSERT_MESSAGE_THREAD
    edits.try_emplace (&edit);
}

void DeviceTaps::remove (const tracktion::Edit& edit)
{
    JUCE_ASSERT_MESSAGE_THREAD
    edits.erase (&edit);
}

std::shared_ptr<SignalTap> DeviceTaps::tapFor (const tracktion::Edit& edit, tracktion::EditItemID deviceId)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto entry = edits.find (&edit);
    if (entry == edits.end())
        return nullptr;
    auto& tap = entry->second[deviceId];
    if (tap == nullptr)
        tap = std::make_shared<SignalTap> (SignalTap::Signals::inputAndOutput);
    return tap;
}

//==============================================================================
namespace
{
class SignalTapNode final : public tracktion::graph::Node
{
public:
    SignalTapNode (std::unique_ptr<tracktion::graph::Node> inputNode, std::shared_ptr<SignalTap> tapToFeed,
                   TapSide sideToFeed)
        : input (std::move (inputNode))
        , tap (std::move (tapToFeed))
        , side (sideToFeed)
    {
        setOptimisations ({tracktion::graph::ClearBuffers::no, tracktion::graph::AllocateAudioBuffer::no});
        reservedBuffer.reserve (reservedMessages);
    }

    tracktion::graph::NodeProperties getNodeProperties() override
    {
        auto props = input->getNodeProperties();
        if (props.nodeID != 0)
            tracktion::hash_combine (props.nodeID, static_cast<std::size_t> (0x5649425349475441ull) +
                                                       static_cast<std::size_t> (side)); // "VIBSIGTA"
        return props;
    }

    std::vector<tracktion::graph::Node*> getDirectInputNodes() override { return {input.get()}; }
    bool isReadyToProcess() override { return input->hasProcessed(); }

    void prepareToPlay (const tracktion::graph::PlaybackInitialisationInfo& info) override
    {
        sampleRate = info.sampleRate;
    }

    void process (ProcessContext& pc) override
    {
        auto source = input->getProcessedOutput();
        jassert (pc.buffers.audio.getSize() == source.audio.getSize());
        setAudioOutput (input.get(), source.audio);

        // Copied, not swapped, into a buffer reserved on the message thread: a swap would give the node before this one
        // a buffer without room (the live note node needs its reserved one, LiveNoteInput.cpp).
        auto& midi = pc.buffers.midi;
        if (!std::exchange (bufferInstalled, true))
            midi.swapWith (reservedBuffer);
        midi.copyFrom (source.midi);

        const auto numFrames = static_cast<int> (source.audio.getNumFrames());
        const auto channels = source.audio.getNumChannels();
        const auto* const left = channels > 0 ? source.audio.getChannel (0).data.data : nullptr;
        const auto* const right = channels > 1 ? source.audio.getChannel (1).data.data : left;
        if (side == TapSide::input)
            tap->captureInput (left, right, numFrames);
        else
            tap->captureOutput (left, right, numFrames, sampleRate);
    }

private:
    static constexpr int reservedMessages = 512; ///< as the live note node: all its messages and as many others

    std::unique_ptr<tracktion::graph::Node> input;
    std::shared_ptr<SignalTap> tap;
    const TapSide side;
    double sampleRate = 48000.0;
    tracktion::MidiMessageArray reservedBuffer;
    bool bufferInstalled = false;
};
} // namespace

std::unique_ptr<tracktion::graph::Node> makeSignalTapNode (std::unique_ptr<tracktion::graph::Node> input,
                                                           std::shared_ptr<SignalTap> tap, TapSide side)
{
    if (input == nullptr || tap == nullptr)
        return input;
    return std::make_unique<SignalTapNode> (std::move (input), std::move (tap), side);
}
} // namespace vibe::audio
