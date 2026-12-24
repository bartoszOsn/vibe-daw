#include "vibe/audio/BuiltinSampler.h"

#include "vibe/audio/TrackFader.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <set>

namespace vibe::audio
{
namespace
{
namespace IDs = tracktion::IDs;

/** How often the message thread frees sound sets the audio side handed back (while any may be outstanding). */
constexpr int collectIntervalMs = 250;

/** Collect ticks in a row with nothing handed back after which the timer stops (it restarts on the next publish). */
constexpr int maxIdleCollectTicks = 4;

/** 4-point cubic Hermite (Catmull-Rom) interpolation between y1 (t = 0) and y2 (t = 1). */
inline float hermite (float y0, float y1, float y2, float y3, float t) noexcept
{
    const auto c1 = 0.5f * (y2 - y0);
    const auto c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const auto c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + y1;
}

inline float sampleAt (const float* data, int length, int index) noexcept
{
    return index >= 0 && index < length ? data[index] : 0.0f;
}

bool isSound (const juce::ValueTree& tree)
{
    return tree.hasType (IDs::SOUND);
}

/** Wraps a newly created ref-counted object (no raw new; the Ptr owns it, as Tracktion's own Ptr types do). */
template <typename Object>
juce::ReferenceCountedObjectPtr<Object> makeShared()
{
    return juce::ReferenceCountedObjectPtr<Object> (std::make_unique<Object>().release());
}
} // namespace

namespace SamplerProperties
{
const juce::Identifier soundId ("soundId");
const juce::Identifier pan ("pan");
const juce::Identifier startSeconds ("startSeconds");
const juce::Identifier endSeconds ("endSeconds");
const juce::Identifier chokeGroup ("chokeGroup");
} // namespace SamplerProperties

const char* BuiltinSamplerPlugin::xmlTypeName = "vibeSampler";

BuiltinSamplerPlugin::BuiltinSamplerPlugin (tracktion::PluginCreationInfo info)
    : tracktion::Plugin (info)
{
    // Loaded on demand (loadPendingSounds) or from the message loop; the Edit may still be loading here.
    triggerAsyncUpdate();
}

BuiltinSamplerPlugin::~BuiltinSamplerPlugin()
{
    notifyListenersOfDeletion();
    cancelPendingUpdate();
    stopTimer();
    // No graph renders this plugin any more: every owned set (pending, active, draining, handed back) goes now.
    pending.store (nullptr);
    ownedSets.clear();
}

//==============================================================================
// Message thread

void BuiltinSamplerPlugin::soundsChanged()
{
    triggerAsyncUpdate();
}

void BuiltinSamplerPlugin::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    if (isSound (tree) && tree.getParent() == state)
        soundsChanged();
    tracktion::Plugin::valueTreePropertyChanged (tree, property);
}

void BuiltinSamplerPlugin::valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& child)
{
    if (parent == state && isSound (child))
        soundsChanged();
    tracktion::Plugin::valueTreeChildAdded (parent, child);
}

void BuiltinSamplerPlugin::valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& child, int index)
{
    if (parent == state && isSound (child))
        soundsChanged();
    tracktion::Plugin::valueTreeChildRemoved (parent, child, index);
}

void BuiltinSamplerPlugin::valueTreeRedirected (juce::ValueTree& tree)
{
    soundsChanged();
    tracktion::Plugin::valueTreeRedirected (tree);
}

void BuiltinSamplerPlugin::handleAsyncUpdate()
{
    reloadSounds();
}

void BuiltinSamplerPlugin::loadPendingSounds()
{
    handleUpdateNowIfNeeded();
}

std::vector<int> BuiltinSamplerPlugin::soundNumbers (const juce::ValueTree& samplerState)
{
    std::vector<int> numbers;
    std::set<int> used;
    for (const auto& child : samplerState)
    {
        if (!isSound (child))
            continue;
        const auto id = child[SamplerProperties::soundId].toString();
        const auto digits = id.substring (1);
        const auto valid = id.startsWithChar ('s') && digits.isNotEmpty() && digits.length() <= 9 &&
                           digits.containsOnly ("0123456789") && !digits.startsWithChar ('0');
        const auto number = valid ? digits.getIntValue() : 0;
        numbers.push_back (number > 0 && used.insert (number).second ? number : 0);
    }
    for (std::size_t i = 0; i < numbers.size(); ++i)
        if (numbers[i] == 0)
        {
            auto number = static_cast<int> (i) + 1;
            while (!used.insert (number).second)
                ++number;
            numbers[i] = number;
        }
    return numbers;
}

std::optional<BuiltinSamplerPlugin::LoadedSound> BuiltinSamplerPlugin::loadedSound (int soundNumber) const
{
    if (latestSet != nullptr)
        for (const auto& zone : latestSet->zones)
            if (zone.soundNumber == soundNumber)
                return LoadedSound{zone.data->buffer, zone.data->sampleRate};
    return std::nullopt;
}

std::optional<BuiltinSamplerPlugin::LoadedSound> BuiltinSamplerPlugin::preloadFile (const juce::File& file)
{
    auto data = findLoaded (file, SoundSet{});
    if (data == nullptr)
    {
        data = readSample (file);
        if (data == nullptr)
            return std::nullopt;
        preloaded.push_back (data);
    }
    return LoadedSound{data->buffer, data->sampleRate};
}

BuiltinSamplerPlugin::SampleData::Ptr BuiltinSamplerPlugin::findLoaded (const juce::File& file,
                                                                        const SoundSet& building) const
{
    for (const auto& zone : building.zones)
        if (zone.data->file == file)
            return zone.data;
    if (latestSet != nullptr)
        for (const auto& zone : latestSet->zones)
            if (zone.data->file == file)
                return zone.data;
    for (const auto& data : preloaded)
        if (data->file == file)
            return data;
    return nullptr;
}

BuiltinSamplerPlugin::SampleData::Ptr BuiltinSamplerPlugin::readSample (const juce::File& file) const
{
    if (!file.existsAsFile())
        return nullptr;
    const std::unique_ptr<juce::AudioFormatReader> reader (
        edit.engine.getAudioFileFormatManager().readFormatManager.createReaderFor (file));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0 || reader->lengthInSamples <= 0 ||
        reader->lengthInSamples > std::numeric_limits<int>::max())
        return nullptr;

    auto data = makeShared<SampleData>();
    data->file = file;
    data->sampleRate = reader->sampleRate;
    const auto length = static_cast<int> (reader->lengthInSamples);
    data->buffer.setSize (static_cast<int> (std::min (reader->numChannels, 2u)), length);
    if (!reader->read (&data->buffer, 0, length, 0, true, data->buffer.getNumChannels() > 1))
        return nullptr;
    return data;
}

void BuiltinSamplerPlugin::reloadSounds()
{
    cancelPendingUpdate();

    auto set = makeShared<SoundSet>();
    const auto numbers = soundNumbers (state);
    std::size_t index = 0;
    for (const auto& child : state)
    {
        if (!isSound (child))
            continue;
        const auto number = numbers[index++];
        const auto file = tracktion::SourceFileReference::findFileFromString (edit, child[IDs::source].toString());
        auto data = findLoaded (file, *set);
        if (data == nullptr)
            data = readSample (file);
        if (data == nullptr)
            continue; // missing or unreadable file: the sound stays silent

        Zone zone;
        zone.data = data;
        zone.soundNumber = number;
        zone.keyNote = juce::jlimit (0, 127, static_cast<int> (child[IDs::keyNote]));
        zone.minNote = juce::jlimit (0, 127, static_cast<int> (child[IDs::minNote]));
        zone.maxNote = juce::jlimit (0, 127, static_cast<int> (child[IDs::maxNote]));
        const auto gain =
            juce::Decibels::decibelsToGain (static_cast<float> (static_cast<double> (child[IDs::gainDb])));
        const auto pan = std::clamp (static_cast<float> (child[SamplerProperties::pan]), -1.0f, 1.0f);
        const auto panGains = TrackFaderPlugin::gainsFor (0.0f, pan); // exactly 1 / 1 at the centre
        zone.gainLeft = gain * panGains.left;
        zone.gainRight = gain * panGains.right;

        const auto length = data->buffer.getNumSamples();
        const auto sampleAtSeconds = [&data, length] (const juce::var& seconds)
        {
            const auto sample = std::round (static_cast<double> (seconds) * data->sampleRate);
            return sample > 0.0 ? static_cast<int> (std::min (sample, static_cast<double> (length))) : 0; // 0 for NaN
        };
        zone.firstSample = std::min (sampleAtSeconds (child[SamplerProperties::startSeconds]), length - 1);
        zone.endSample = length;
        if (static_cast<double> (child[SamplerProperties::endSeconds]) > 0.0)
            zone.endSample = std::max (sampleAtSeconds (child[SamplerProperties::endSeconds]), zone.firstSample + 1);
        zone.chokeGroup = static_cast<int> (child[SamplerProperties::chokeGroup]);
        set->zones.push_back (std::move (zone));
    }
    publish (std::move (set));
    preloaded.clear();
}

void BuiltinSamplerPlugin::publish (SoundSet::Ptr set)
{
    collectRetiredSoundSets();
    latestSet = set;
    ownedSets.push_back (set);
    // A set still waiting in the slot was never seen by the audio side: free it now.
    if (auto* skipped = pending.exchange (set.get(), std::memory_order_acq_rel))
        dropOwned (skipped);
    idleCollectTicks = 0;
    startTimer (collectIntervalMs);
}

void BuiltinSamplerPlugin::dropOwned (const SoundSet* set)
{
    const auto found =
        std::find_if (ownedSets.begin(), ownedSets.end(), [set] (const SoundSet::Ptr& owned) { return owned == set; });
    if (found != ownedSets.end())
        ownedSets.erase (found);
}

void BuiltinSamplerPlugin::collectRetiredSoundSets()
{
    const auto scope = retireFifo.read (retireFifo.getNumReady());
    scope.forEach ([this] (int index) { dropOwned (retireSlots[static_cast<std::size_t> (index)]); });
}

void BuiltinSamplerPlugin::timerCallback()
{
    idleCollectTicks = retireFifo.getNumReady() > 0 ? 0 : idleCollectTicks + 1;
    collectRetiredSoundSets();
    // At most the latest set remains (pending or playing): nothing more can come back until the next publish.
    // Otherwise stop after a few ticks with nothing handed back (no graph is processing this plugin, e.g. the
    // transport is stopped): sets handed back later are freed by the next publish (or the destructor).
    if (ownedSets.size() <= 1 || idleCollectTicks >= maxIdleCollectTicks)
        stopTimer();
}

bool BuiltinSamplerPlugin::isCollectingRetiredSoundSets() const noexcept
{
    return isTimerRunning();
}

int BuiltinSamplerPlugin::getNumLoadedSounds() const noexcept
{
    return latestSet != nullptr ? static_cast<int> (latestSet->zones.size()) : 0;
}

void BuiltinSamplerPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    requestedSampleRate.store (info.sampleRate);
    resetRequested.store (true);
}

void BuiltinSamplerPlugin::deinitialise()
{
    resetRequested.store (true);
}

void BuiltinSamplerPlugin::reset()
{
    resetRequested.store (true);
}

void BuiltinSamplerPlugin::midiPanic()
{
    resetRequested.store (true);
}

//==============================================================================
// Audio thread

void BuiltinSamplerPlugin::retire (SoundSet* set) noexcept
{
    // Callers make sure there is room (takePendingSet checks for two free slots).
    const auto scope = retireFifo.write (1);
    if (scope.blockSize1 > 0)
        retireSlots[static_cast<std::size_t> (scope.startIndex1)] = set;
    else if (scope.blockSize2 > 0)
        retireSlots[static_cast<std::size_t> (scope.startIndex2)] = set;
}

void BuiltinSamplerPlugin::resetVoices() noexcept
{
    voices.fill (Voice{});
    noteCounter = 0;
}

void BuiltinSamplerPlugin::takePendingSet() noexcept
{
    // The set before the active one is still fading out (for at most releaseSeconds), or there is no room to hand sets
    // back: keep the current set for another block.
    if (drainingSet != nullptr || retireFifo.getFreeSpace() < 2 || pending.load (std::memory_order_relaxed) == nullptr)
        return;
    auto* next = pending.exchange (nullptr, std::memory_order_acq_rel);
    if (next == nullptr)
        return;

    for (auto& voice : voices)
        if (voice.set != nullptr)
            moveVoice (voice, *next);
    drainingSet = activeSet;
    activeSet = next;
}

void BuiltinSamplerPlugin::moveVoice (Voice& voice, const SoundSet& target) noexcept
{
    for (const auto& zone : target.zones)
    {
        if (zone.soundNumber != voice.zone->soundNumber || zone.data.get() != voice.zone->data.get())
            continue;
        const auto left = zone.gainLeft * voice.velocityGain;
        const auto right = zone.gainRight * voice.velocityGain;
        const auto changed = !juce::exactlyEqual (zone.gainLeft, voice.zone->gainLeft) ||
                             !juce::exactlyEqual (zone.gainRight, voice.zone->gainRight);
        if (changed)
        {
            voice.rampSamples = std::max (1, static_cast<int> (smoothingSeconds * currentRate));
            voice.stepLeft = (left - voice.gainLeft) / static_cast<float> (voice.rampSamples);
            voice.stepRight = (right - voice.gainRight) / static_cast<float> (voice.rampSamples);
        }
        voice.set = &target;
        voice.zone = &zone;
        return;
    }
    releaseVoice (voice); // the sound is gone or has another file
}

void BuiltinSamplerPlugin::retireDrainedSet() noexcept
{
    if (drainingSet == nullptr)
        return;
    for (const auto& voice : voices)
        if (voice.set == drainingSet)
            return;
    retire (drainingSet);
    drainingSet = nullptr;
}

void BuiltinSamplerPlugin::startVoice (const Zone& zone, int note, float velocityGain) noexcept
{
    // A free voice, else the oldest one (deterministic: by start order).
    auto* target = &voices.front();
    for (auto& voice : voices)
    {
        if (voice.set == nullptr)
        {
            target = &voice;
            break;
        }
        if (voice.startOrder < target->startOrder)
            target = &voice;
    }

    Voice voice;
    voice.set = activeSet;
    voice.zone = &zone;
    voice.note = note;
    voice.held = true;
    voice.startOrder = ++noteCounter;
    voice.increment = std::pow (2.0, (note - zone.keyNote) / 12.0) * zone.data->sampleRate / currentRate;
    voice.position = zone.firstSample;
    voice.velocityGain = velocityGain;
    voice.gainLeft = zone.gainLeft * velocityGain;
    voice.gainRight = zone.gainRight * velocityGain;
    *target = voice;
}

void BuiltinSamplerPlugin::chokeOthers (const Zone& zone) noexcept
{
    if (zone.chokeGroup <= 0)
        return;
    for (auto& voice : voices)
        if (voice.set != nullptr && voice.zone->chokeGroup == zone.chokeGroup &&
            voice.zone->soundNumber != zone.soundNumber)
            releaseVoice (voice, chokeSeconds);
}

void BuiltinSamplerPlugin::startNote (int note, float velocity) noexcept
{
    if (activeSet == nullptr)
        return;
    const auto velocityDb = velocityRangeDb * (std::clamp (velocity, 0.0f, 1.0f) - 1.0f);
    // Velocity 127 is exactly unity (bit-exact pass-through of a 0 dB sound at rate 1).
    const auto velocityGain = velocity >= 1.0f ? 1.0f : juce::Decibels::decibelsToGain (velocityDb, -1000.0f);
    const auto plays = [note] (const Zone& zone) { return note >= zone.minNote && note <= zone.maxNote; };
    // First, so that sounds on the same key never cut each other within one note.
    for (const auto& zone : activeSet->zones)
        if (plays (zone))
            chokeOthers (zone);
    for (const auto& zone : activeSet->zones)
        if (plays (zone))
            startVoice (zone, note, velocityGain);
}

void BuiltinSamplerPlugin::releaseVoice (Voice& voice, double seconds) noexcept
{
    if (voice.set == nullptr || voice.releasing)
        return;
    voice.held = false;
    voice.releasing = true;
    voice.fadeStep = static_cast<float> (1.0 / std::max (1.0, seconds * currentRate));
}

void BuiltinSamplerPlugin::releaseNote (int note) noexcept
{
    for (auto& voice : voices)
        if (voice.held && voice.note == note)
            releaseVoice (voice);
}

void BuiltinSamplerPlugin::releaseAll() noexcept
{
    for (auto& voice : voices)
        releaseVoice (voice);
}

void BuiltinSamplerPlugin::handleMidi (const juce::MidiMessage& message) noexcept
{
    if (message.isNoteOn())
        startNote (message.getNoteNumber(), message.getFloatVelocity());
    else if (message.isNoteOff())
        releaseNote (message.getNoteNumber());
    else if (message.isAllNotesOff() || message.isAllSoundOff())
        releaseAll();
}

void BuiltinSamplerPlugin::renderVoice (Voice& voice, float* left, float* right, int numSamples) noexcept
{
    const auto& source = voice.zone->data->buffer;
    const auto length = source.getNumSamples();
    const auto* sourceLeft = source.getReadPointer (0);
    const auto* sourceRight = source.getNumChannels() > 1 ? source.getReadPointer (1) : sourceLeft;

    // A sound that ends before its file fades out just before its end (over at most half of what it plays).
    const auto& zone = *voice.zone;
    auto fadeOutFrom = std::numeric_limits<double>::infinity();
    auto fadeOutSeconds = 0.0;
    if (zone.endSample < length)
    {
        const auto playedSeconds = (zone.endSample - zone.firstSample) / (voice.increment * currentRate);
        fadeOutSeconds = std::min (releaseSeconds, 0.5 * playedSeconds);
        fadeOutFrom = zone.endSample - fadeOutSeconds * currentRate * voice.increment;
    }

    for (int i = 0; i < numSamples; ++i)
    {
        if (voice.position >= fadeOutFrom)
        {
            // More than one step past that point: the end was moved to before the note's position. It then plays on
            // for a whole release, however short the sound is now. Nothing if it fades out already.
            const auto endMoved = voice.position - fadeOutFrom > voice.increment;
            releaseVoice (voice, endMoved ? releaseSeconds : fadeOutSeconds);
        }

        const auto whole = static_cast<int> (voice.position);
        if (whole >= length)
        {
            voice = Voice{};
            return;
        }

        if (voice.rampSamples > 0)
        {
            --voice.rampSamples;
            voice.gainLeft =
                voice.rampSamples > 0 ? voice.gainLeft + voice.stepLeft : zone.gainLeft * voice.velocityGain;
            voice.gainRight =
                voice.rampSamples > 0 ? voice.gainRight + voice.stepRight : zone.gainRight * voice.velocityGain;
        }
        auto gainLeft = voice.gainLeft;
        auto gainRight = voice.gainRight;
        if (voice.releasing)
        {
            voice.fade -= voice.fadeStep;
            if (voice.fade <= 0.0f)
            {
                voice = Voice{};
                return;
            }
            gainLeft *= voice.fade;
            gainRight *= voice.fade;
        }

        const auto t = static_cast<float> (voice.position - whole);
        float l = 0.0f;
        float r = 0.0f;
        if (juce::exactlyEqual (t, 0.0f))
        {
            l = sourceLeft[whole];
            r = sourceRight[whole];
        }
        else
        {
            l = hermite (sampleAt (sourceLeft, length, whole - 1), sourceLeft[whole],
                         sampleAt (sourceLeft, length, whole + 1), sampleAt (sourceLeft, length, whole + 2), t);
            r = sourceRight == sourceLeft
                    ? l
                    : hermite (sampleAt (sourceRight, length, whole - 1), sourceRight[whole],
                               sampleAt (sourceRight, length, whole + 1), sampleAt (sourceRight, length, whole + 2), t);
        }

        left[i] += l * gainLeft;
        if (right != nullptr)
            right[i] += r * gainRight;
        voice.position += voice.increment;
    }
}

void BuiltinSamplerPlugin::render (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept
{
    if (numSamples <= 0 || buffer.getNumChannels() == 0)
        return;
    auto* left = buffer.getWritePointer (0, startSample);
    auto* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1, startSample) : nullptr;
    for (auto& voice : voices)
        if (voice.set != nullptr)
            renderVoice (voice, left, right, numSamples);
}

void BuiltinSamplerPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr || context.bufferNumSamples <= 0)
        return;

    SCOPED_REALTIME_CHECK

    const auto skipped = skippedBlocks.skipped (context.isRendering);
    if (resetRequested.exchange (false) || skipped)
    {
        resetVoices();
        const auto rate = requestedSampleRate.load();
        currentRate = rate > 0.0 ? rate : 44100.0;
    }
    retireDrainedSet();
    takePendingSet();
    retireDrainedSet();

    auto& buffer = *context.destBuffer;
    const auto start = context.bufferStartSample;
    const auto numSamples = context.bufferNumSamples;

    // An instrument replaces whatever audio reaches it.
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        buffer.clear (channel, start, numSamples);

    int done = 0;
    if (auto* midi = context.bufferForMidiMessages)
    {
        if (midi->isAllNotesOff)
            releaseAll();

        for (const auto& message : *midi)
        {
            // Timestamps are seconds relative to the start of this block.
            const auto seconds = message.getTimeStamp() + context.midiBufferOffset;
            const auto at = std::clamp (static_cast<int> (std::llround (seconds * currentRate)), done, numSamples);
            render (buffer, start + done, at - done);
            done = at;
            handleMidi (message);
        }
    }

    render (buffer, start + done, numSamples - done);
}
} // namespace vibe::audio
