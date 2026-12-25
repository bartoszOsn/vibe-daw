#include "vibe/model/Transport.h"

#include "vibe/EngineHost.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/PlaybackBrake.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Clips.h"
#include "vibe/model/CompressedAudio.h"
#include "vibe/model/Metronome.h"

#include <tracktion_graph/tracktion_graph.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>

namespace vibe::model
{
namespace
{
double toBeats (tracktion::Edit& edit, tracktion::TimePosition time)
{
    return edit.tempoSequence.toBeats (time).inBeats();
}

tracktion::TimePosition toTime (tracktion::Edit& edit, double beats)
{
    return edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (beats));
}

/** The loop range in beats as stored by setLoop(), if the Edit has one (Edits from elsewhere may not). */
std::optional<std::pair<double, double>> storedLoopBeats (tracktion::Edit& edit)
{
    const auto& state = edit.getTransport().state;
    if (!state.hasProperty (loopStartProperty()) || !state.hasProperty (loopLengthProperty()))
        return std::nullopt;
    return std::pair{static_cast<double> (state[loopStartProperty()]),
                     static_cast<double> (state[loopLengthProperty()])};
}

/** Runs `change` (a tempo or time signature change) while keeping everything that is placed in beats at its
    beat position: clips and automation (Tracktion's EditTimecodeRemapperSnapshot, recorded in the UndoManager
    via the clips' state), clip loops, the content of warped clips and audio clip fade lengths (restoreClipLoops,
    restoreWarpedClips, restoreFadeBeats, recorded likewise) and the playhead (not project state, not recorded). The
    loop follows through LoopTimeSync. */
template <typename Change>
void changeTempoMapKeepingBeats (tracktion::Edit& edit, Change&& change)
{
    const auto playheadBeats = toBeats (edit, playheadTime (edit));

    const auto fades = storedFadeBeats (edit);
    const auto loops = storedClipLoops (edit);
    const auto warped = storedWarpedClips (edit);
    tracktion::EditTimecodeRemapperSnapshot snapshot;
    snapshot.savePreChangeState (edit);
    change();
    snapshot.remapEdit (edit);   // also calls TempoSequence::updateTempoData()
    restoreClipLoops (loops);    // T-119; before the fades, which need the clips at their final place
    restoreWarpedClips (warped); // T-132; likewise
    restoreFadeBeats (fades);    // Tracktion keeps fades in seconds; keep them in beats (T-094)

    syncLoopTimes (edit);
    setPlayheadBeats (edit, playheadBeats);
}
} // namespace

tracktion::TimePosition recordPlayHeadStart (const tracktion::Edit& edit, tracktion::TimePosition position)
{
    // As TransportControl::performRecord(): the snap to 0 first, then the count-in (re-review R2).
    auto start = position;
    if (tracktion::abs (start - tracktion::TimePosition()) < tracktion::TimeDuration::fromSeconds (0.005))
        start = tracktion::TimePosition();
    if (const auto countIn = edit.getNumCountInBeats(); countIn > 0)
        start = edit.tempoSequence.toTime (edit.tempoSequence.toBeats (start) -
                                           tracktion::BeatDuration::fromBeats (countIn + 0.5));
    return start;
}

tracktion::TimePosition playheadTime (tracktion::Edit& edit)
{
    auto& transport = edit.getTransport();
    if (transport.isPlaying())
        if (auto* context = transport.getCurrentPlaybackContext())
            return context->getPosition();

    return transport.getPosition();
}

namespace
{
/** Listens to every track of `edit` while it exists, and does nothing: see allocatePlaybackContext(). */
class ScopedTrackListener final : tracktion::AudioTrack::Listener
{
public:
    explicit ScopedTrackListener (tracktion::Edit& edit)
        : tracks (tracktion::getAudioTracks (edit))
    {
        for (auto* track : tracks)
            track->addListener (this);
    }
    ~ScopedTrackListener() override
    {
        for (auto* track : tracks)
            track->removeListener (this);
    }
    ScopedTrackListener (const ScopedTrackListener&) = delete;
    ScopedTrackListener& operator= (const ScopedTrackListener&) = delete;

private:
    void injectLiveMidiMessage (tracktion::AudioTrack&, const tracktion::MidiMessageWithSource&, bool&) override {}
    void recordedMidiMessageSentToPlugins (tracktion::AudioTrack&, const juce::MidiMessage&) override {}

    const juce::Array<tracktion::AudioTrack*> tracks;
};
} // namespace

void allocatePlaybackContext (tracktion::Edit& edit)
{
    JUCE_ASSERT_MESSAGE_THREAD
    // Tracktion asks for the rebuild when a track gets its first listener. With a listener on every track, the nodes of
    // the new graph are not the first ones. The requests made so far need no rebuild while there is no context.
    {
        std::optional<ScopedTrackListener> listener;
        if (edit.getTransport().getCurrentPlaybackContext() == nullptr)
        {
            listener.emplace (edit);
            edit.dispatchPendingUpdatesSynchronously();
        }
        edit.getTransport().ensureContextAllocated();
    }
    edit.dispatchPendingUpdatesSynchronously(); // a change of the project since the graph was built
}

void syncPlaybackContextToDevice (tracktion::Edit& edit)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto* context = edit.getTransport().getCurrentPlaybackContext();
    auto& devices = edit.engine.getDeviceManager();
    const auto sampleRate = devices.getSampleRate();
    const auto blockSize = devices.getBlockSize();
    if (context == nullptr || devices.deviceManager.getCurrentAudioDevice() == nullptr || sampleRate <= 0.0 ||
        blockSize <= 0)
        return;

    // The audio thread runs Tracktion's whole callback (which advances the stream time at its end) under this lock.
    const juce::ScopedLock audioCallback (devices.deviceManager.getAudioCallbackLock());
    const double streamTime = devices.getCurrentStreamTime(); // where the next block starts
    context->resyncToGlobalStreamTime ({streamTime, streamTime + blockSize / sampleRate}, sampleRate);
}

tracktion::TimePosition continuedPlayheadTime (tracktion::Edit& edit, tracktion::TimePosition from,
                                               tracktion::TimeDuration elapsed)
{
    auto& transport = edit.getTransport();
    const auto loop = transport.getLoopRange();
    const auto loopLength = loop.getLength().inSeconds();
    if (!transport.looping.get() || loopLength <= 0.0)
        return from + elapsed;

    // Outside the loop, Tracktion starts playback at the loop start (performPlay()).
    const auto start = from >= loop.getStart() && from < loop.getEnd() ? from : loop.getStart();
    const auto continued = start + elapsed;
    if (continued < loop.getEnd())
        return continued;

    const auto intoLoop = std::fmod ((continued - loop.getStart()).inSeconds(), loopLength);
    return loop.getStart() + tracktion::TimeDuration::fromSeconds (intoLoop);
}

bool isActuallyPlaying (tracktion::Edit& edit)
{
    auto& transport = edit.getTransport();
    if (!transport.isPlaying())
        return false;

    const auto* context = transport.getCurrentPlaybackContext();
    return context != nullptr && (context->isPlaying() || context->isPlayPending());
}

schema::Loop loopOf (tracktion::Edit& edit)
{
    auto& transport = edit.getTransport();

    schema::Loop loop;
    loop.enabled = transport.looping.get();
    if (const auto stored = storedLoopBeats (edit))
    {
        loop.start = stored->first;
        loop.length = stored->second;
    }
    else
    {
        const auto range = transport.getLoopRange();
        const auto start = toBeats (edit, range.getStart());
        loop.start = roundBeats (start);
        loop.length = roundBeats (toBeats (edit, range.getEnd()) - start);
    }
    loop.start = std::max (0.0, loop.start);
    loop.length = std::max (0.0, loop.length);
    return loop;
}

schema::AudioOutput audioOutputOf (tracktion::Engine& engine)
{
    auto& audioDeviceManager = engine.getDeviceManager().deviceManager;

    schema::AudioOutput output;
    output.isNull = true;
    output.sampleRate = 0.0;
    output.bufferSize = 0;

    if (auto* device = audioDeviceManager.getCurrentAudioDevice())
    {
        output.name = device->getName().toStdString();
        output.type = device->getTypeName().toStdString();
        output.sampleRate = device->getCurrentSampleRate();
        output.bufferSize = std::max (0, device->getCurrentBufferSizeSamples());
        output.isNull = audio::asNullRealtimeDevice (device) != nullptr;
    }
    return output;
}

schema::TransportState transportStateOf (tracktion::Edit& edit)
{
    auto& transport = edit.getTransport();
    const auto& tempoSequence = edit.tempoSequence;
    const auto time = std::max (tracktion::TimePosition(), playheadTime (edit));

    schema::TransportState state;
    state.playing = isActuallyPlaying (edit);
    state.position = std::max (0.0, roundBeats (toBeats (edit, time)));
    state.positionSeconds = time.inSeconds();
    state.tempoBpm = tempoSequence.getTempo (0)->getBpm();
    const auto* timeSig = tempoSequence.getTimeSig (0);
    state.timeSignature.numerator = timeSig->numerator.get();
    state.timeSignature.denominator = timeSig->denominator.get();
    state.loop = loopOf (edit);
    state.metronome = metronomeOf (edit);
    state.audioOutput = audioOutputOf (edit.engine);
    return state;
}

void setLoop (tracktion::Edit& edit, const schema::Loop& loop)
{
    auto state = edit.getTransport().state;
    auto* undoManager = &edit.getUndoManager();
    state.setProperty (loopStartProperty(), loop.start, undoManager);
    state.setProperty (loopLengthProperty(), loop.length, undoManager);
    state.setProperty (tracktion::IDs::looping, loop.enabled, undoManager);
    syncLoopTimes (edit);
    applyLoopToPlayHead (edit);
}

namespace
{
/** The loop range as Tracktion's transport timer gives it to the play head (TransportControl::timerCallback()). */
juce::Range<std::int64_t> playHeadLoopRange (tracktion::Edit& edit, double sampleRate)
{
    auto& transport = edit.getTransport();
    if (!transport.looping.get())
        return {};
    const auto range = transport.getLoopRange();
    const auto shortestEnd = range.getStart() + tracktion::TimeDuration::fromSeconds (0.001);
    return tracktion::toSamples (range.withEnd (std::max (range.getEnd(), shortestEnd)), sampleRate);
}

/** False if the play head of `edit` still has an earlier loop. */
bool playHeadHasLoop (tracktion::Edit& edit)
{
    auto* context = edit.getTransport().getCurrentPlaybackContext();
    const auto* playHead = context != nullptr ? context->getNodePlayHead() : nullptr;
    if (playHead == nullptr)
        return true;
    const bool looping = edit.getTransport().looping.get();
    return playHead->isLooping() == looping &&
           (!looping || playHead->getLoopRange() == playHeadLoopRange (edit, context->getSampleRate()));
}
} // namespace

void applyLoopToPlayHead (tracktion::Edit& edit)
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (playHeadHasLoop (edit))
        return;

    auto& transport = edit.getTransport();
    auto& context = *transport.getCurrentPlaybackContext();
    auto& playHead = *context.getNodePlayHead();
    const auto sampleRate = context.getSampleRate();
    const bool looping = transport.looping.get();
    const auto range = playHeadLoopRange (edit, sampleRate);

    // The audio thread is between two blocks while this is held.
    const juce::ScopedLock audioCallback (edit.engine.getDeviceManager().deviceManager.getAudioCallbackLock());
    if (!playHead.isPlaying())
    {
        // The old loop may have kept the play head from the stored position, and Tracktion's timer copies the position
        // of the play head into the stored one.
        playHead.setLoopRange (looping, range, false);
        playHead.setPosition (tracktion::toSamples (transport.getPosition(), sampleRate));
        // The timer reads the audible position, which has the old place until the next audio block. Setting the stored
        // position changes nothing, but the timer then leaves it alone for 200 ms.
        transport.setPosition (transport.getPosition());
        return;
    }

    const auto nextBlock = playHead.getReferenceSampleRange().getEnd();
    auto next = playHead.referenceSamplePositionToTimelinePosition (nextBlock);
    playHead.setLoopRange (looping, range);
    if (looping && !range.contains (next))
        next = range.getStart();
    // Tracktion clips the position of the last block into the new loop, so the next one would skip a block at the loop
    // start. A seek that has not been applied yet comes first.
    if (playHead.referenceSamplePositionToTimelinePosition (nextBlock) != next && !context.getPendingPositionChange())
        context.postPosition (tracktion::TimePosition::fromSamples (next, sampleRate), std::nullopt);
}

void syncLoopTimes (tracktion::Edit& edit)
{
    const auto stored = storedLoopBeats (edit);
    if (!stored)
        return;

    edit.tempoSequence.updateTempoData(); // a tempo change may not have been applied to the tempo map yet
    const auto start = toTime (edit, stored->first);
    const auto end = toTime (edit, stored->first + stored->second);
    // Invalid Edits (e.g. a negative tempo in a file that project.open is about to reject) give no usable range.
    if (!std::isfinite (start.inSeconds()) || !std::isfinite (end.inSeconds()) || end < start)
        return;

    const tracktion::TimeRange range (start, end);
    auto& transport = edit.getTransport();
    if (transport.getLoopRange() != range)
        transport.setLoopRange (range); // not recorded: derived from the beats
}

const juce::Identifier& loopStartProperty()
{
    static const juce::Identifier id ("vibeLoopStart");
    return id;
}

const juce::Identifier& loopLengthProperty()
{
    static const juce::Identifier id ("vibeLoopLength");
    return id;
}

void setTempo (tracktion::Edit& edit, double bpm)
{
    auto* tempo = edit.tempoSequence.getTempo (0);
    if (tempo->getBpm() == bpm)
        return;

    // Written to the state directly: TempoSetting::setBpm() clamps to Tracktion's UI range (max 300 BPM),
    // while the schema (like Ableton Live) allows 20..999.
    changeTempoMapKeepingBeats (edit,
                                [&]
                                {
                                    tempo->state.setProperty (tracktion::IDs::bpm, bpm, &edit.getUndoManager());
                                    edit.tempoSequence.updateTempoData();
                                });
}

void setTimeSignature (tracktion::Edit& edit, int numerator, int denominator)
{
    auto* timeSig = edit.tempoSequence.getTimeSig (0);
    if (timeSig->numerator.get() == numerator && timeSig->denominator.get() == denominator)
        return;

    // A beat is always a quarter note here, so this does not move anything; remap anyway so the invariant
    // "beat positions never change" holds even if the tempo map depended on the time signature.
    changeTempoMapKeepingBeats (edit,
                                [&]
                                {
                                    timeSig->numerator = numerator;
                                    timeSig->denominator = denominator;
                                    edit.tempoSequence.updateTempoData();
                                });
}

void setPlayheadBeats (tracktion::Edit& edit, double beats)
{
    auto& transport = edit.getTransport();
    const auto position = toTime (edit, std::max (0.0, beats));

    // T-198: with an earlier loop the play head would clip the position into it. No audio block may run between the
    // two steps: it would play from the old position in the new loop.
    std::optional<juce::ScopedLock> audioCallback;
    if (!playHeadHasLoop (edit))
    {
        audioCallback.emplace (edit.engine.getDeviceManager().deviceManager.getAudioCallbackLock());
        applyLoopToPlayHead (edit);
    }

    // Tracktion ignores a position that equals the stored one, which trails the play head while playing.
    const bool ignored = transport.getPosition() == position;
    transport.setPosition (position);
    if (auto* context = transport.getCurrentPlaybackContext(); ignored && context != nullptr && transport.isPlaying())
        context->postPosition (position, std::nullopt);
}

void initialiseDefaultLoop (tracktion::Edit& edit)
{
    auto state = edit.getTransport().state;
    state.setProperty (loopStartProperty(), 0.0, nullptr);
    state.setProperty (loopLengthProperty(), 16.0, nullptr);
    state.setProperty (tracktion::IDs::looping, false, nullptr);
    syncLoopTimes (edit);
}

LoopTimeSync::LoopTimeSync (tracktion::Edit& editToFollow)
    : edit (editToFollow)
    , tempoState (editToFollow.state.getChildWithName (tracktion::IDs::TEMPOSEQUENCE))
    , transportState (editToFollow.getTransport().state)
{
    jassert (tempoState.isValid());
    tempoState.addListener (this);
    transportState.addListener (this);
    syncLoopTimes (edit);
}

LoopTimeSync::~LoopTimeSync()
{
    tempoState.removeListener (this);
    transportState.removeListener (this);
}

void LoopTimeSync::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree == transportState && property != loopStartProperty() && property != loopLengthProperty())
        return; // playhead updates etc.
    syncLoopTimes (edit);
}

void LoopTimeSync::valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&)
{
    syncLoopTimes (edit);
}

void LoopTimeSync::valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int)
{
    syncLoopTimes (edit);
}

} // namespace vibe::model

namespace vibe::model
{
namespace
{
/** Poll interval of PlaybackController while playing. Tracktion's own transport timer runs at a similar rate. */
constexpr int keepPlayingIntervalMs = 20;
} // namespace

PlaybackController::ScopedSuspend::ScopedSuspend (PlaybackController& controllerToSuspend)
    : controller (controllerToSuspend)
{
    controller.stop();
    ++controller.suspensions;
}

PlaybackController::ScopedSuspend::~ScopedSuspend()
{
    jassert (controller.suspensions > 0);
    --controller.suspensions;
}

double RecordStartReport::startSyncBlocks() const
{
    if (blockSize <= 0 || sampleRate <= 0.0 || streamTimeAtRelease < 0.0)
        return 0.0;
    const auto released = static_cast<double> (tracktion::graph::timeToSample (streamTimeAtRelease, sampleRate));
    return (static_cast<double> (referenceSyncSample) - released) / blockSize;
}

double RecordStartReport::contextOffsetBlocks() const
{
    if (blockSize <= 0 || sampleRate <= 0.0 || streamTime < 0.0)
        return 0.0;
    const auto now = static_cast<double> (tracktion::graph::timeToSample (streamTime, sampleRate));
    return (static_cast<double> (referenceStart) - now) / blockSize;
}

std::string RecordStartReport::describe() const
{
    if (!fromStop)
        return "record start: while playing (punch-in)";
    std::ostringstream text;
    text << "record start: play head " << (playHeadPlaced ? "placed" : "not placed");
    if (playHeadPlaced)
        text << (placeWaitTimedOut ? " (wait TIMED OUT after " : " (applied after ") << placeWaitMs << " ms)";
    text << "; start posts " << (startPostsGuarded ? "guarded" : "NOT guarded");
    if (startPostsGuarded)
        text << " (released at stream time " << streamTimeAtRelease << " s)";
    text << "; play " << (playWaitTimedOut ? "wait TIMED OUT after " : "started after ") << playWaitMs << " ms";
    text << "; then: " << (playing ? "playing" : "NOT playing") << ", stream time " << streamTime
         << " s, reference start " << referenceStart << ", play head " << playheadSample << " (" << sampleRate
         << " Hz, block " << blockSize << "), synced at reference " << referenceSyncSample << " -> "
         << playoutSyncSample << "; context offset " << contextOffsetBlocks() << " blocks (0 = in step)";
    if (startPostsGuarded)
        text << ", start applied " << startSyncBlocks() << " blocks after the release (1 = with the play)";
    return text.str();
}

/** T-116 (see PlaybackController::record()): engaged by recordingAboutToStart() while it exists. */
class PlaybackController::RecordStartGuard final
{
public:
    RecordStartGuard (PlaybackController& owner, bool armed)
        : controller (owner)
        , lock (owner.edit.engine.getDeviceManager().deviceManager.getAudioCallbackLock())
    {
        if (armed)
            controller.recordStartGuard = this;
    }

    ~RecordStartGuard()
    {
        if (controller.recordStartGuard == this)
            controller.recordStartGuard = nullptr;
        if (held)
        {
            // Still under the lock, so no block is running: the next block starts here.
            controller.recordStart.streamTimeAtRelease =
                controller.edit.engine.getDeviceManager().getCurrentStreamTime();
            lock.exit();
        }
    }

    RecordStartGuard (const RecordStartGuard&) = delete;
    RecordStartGuard& operator= (const RecordStartGuard&) = delete;

    void engage()
    {
        if (held)
            return;
        lock.enter();
        held = true;
        controller.recordStart.startPostsGuarded = true;
    }

private:
    PlaybackController& controller;
    const juce::CriticalSection& lock;
    bool held = false;
};

PlaybackController::PlaybackController (tracktion::Edit& editToControl)
    : edit (editToControl)
{
    edit.getTransport().addListener (this);
}

PlaybackController::~PlaybackController()
{
    edit.getTransport().removeListener (this);
    stopTimer();
    if (edit.getTransport().isPlaying())
        edit.getTransport().stop (false, true);
    if (const auto brake = playbackBrake (edit.engine)) // T-207
        brake->playbackEnded();
}

void PlaybackController::play()
{
    if (!isSuspended())
        if (const auto brake = playbackBrake (edit.engine)) // T-207
            brake->playbackRequested();
    if (auto& transport = edit.getTransport(); !isSuspended() && !transport.isPlaying())
    {
        allocatePlaybackContext (edit); // its graph starts the decompression
        // With the loop on, performPlay() starts at the loop start from outside the loop and from its last 0.1 s.
        const auto position = transport.getPosition();
        const auto loop = transport.getLoopRange();
        const bool atLoopStart =
            transport.looping.get() &&
            (position < loop.getStart() || position > loop.getEnd() - tracktion::TimeDuration::fromSeconds (0.1));
        waitForCompressedAudio (atLoopStart ? loop.getStart() : position);
    }
    begin (std::nullopt);
}

void PlaybackController::waitForCompressedAudio (tracktion::TimePosition position)
{
    compressedAudioReady = model::waitForCompressedAudio (edit, position);
}

void PlaybackController::begin (std::optional<tracktion::TimePosition> keepPosition)
{
    if (isSuspended())
        return; // engine code has the Edit detached from the device on purpose (e.g. an offline render)

    const bool starting = !isRunning();
    playRequested = true;
    failedRestarts = 0;
    auto& transport = edit.getTransport();
    if (!transport.isPlaying())
    {
        allocatePlaybackContext (edit);
        startTransport (keepPosition);
    }
    else if (keepPosition)
        keepLoopPosition (*keepPosition);
    // After the start: with the loop on, performPlay() may have moved the position to the loop start.
    if (starting)
        playbackStartBeats = toBeats (edit, transport.getPosition());
    startTimer (keepPlayingIntervalMs);
}

void PlaybackController::startTransport (std::optional<tracktion::TimePosition> keepPosition)
{
    const juce::ScopedLock audioCallback (edit.engine.getDeviceManager().deviceManager.getAudioCallbackLock());
    edit.getTransport().play (false);
    if (keepPosition)
        keepLoopPosition (*keepPosition);
}

void PlaybackController::record()
{
    if (isSuspended())
        return;

    playRequested = true;
    failedRestarts = 0;
    auto& transport = edit.getTransport();
    const bool fromStop = !transport.isPlaying();
    recordStart = {};
    recordStart.fromStop = fromStop;
    if (fromStop) // T-193
    {
        allocatePlaybackContext (edit);
        waitForCompressedAudio (recordPlayHeadStart (edit, transport.getPosition()));
    }
    const bool placed = fromStop && placePlayHeadForRecord();
    {
        // T-116: engaged by recordingAboutToStart() inside performRecord(), released when record() returns.
        // Not const: engage() changes it through recordStartGuard.
        // While it is held, the rest of performRecord() runs with the audio callback blocked. That includes
        // Tracktion's ScreenSaverDefeater (juce::Desktop::setScreenSaverEnabled: an IOPM call on macOS, an X11 call
        // on Linux). It is normally far shorter than a block; on a loaded machine it could cost one glitch at the
        // start of a take from stop, where only input monitoring or the count-in is audible (review T-116 #3).
        RecordStartGuard guard (*this, fromStop);
        transport.record (false);
    }
    if (!transport.isRecording() && !transport.isPlaying())
    {
        // Tracktion refused before it touched the play head: undo the placement (re-review R1).
        if (placed)
            movePlayHeadTo (transport.getPosition());
        endPlayRequest();
        return;
    }
    if (fromStop)
    {
        recordStart.playWaitTimedOut = !waitForPostedPlay();
        noteRecordStartState();
    }
    startTimer (keepPlayingIntervalMs);
}

void PlaybackController::recordingAboutToStart (tracktion::InputDeviceInstance& instance, tracktion::EditItemID)
{
    if (recordStartHookForTesting)
        recordStartHookForTesting (instance);
    // Only inside record() from a stopped transport: a punch-in (arming during a take) posts nothing.
    if (recordStartGuard != nullptr)
        recordStartGuard->engage();
}

bool PlaybackController::placePlayHeadForRecord()
{
    auto& transport = edit.getTransport();
    auto* context = transport.getCurrentPlaybackContext();
    if (context == nullptr || context->getNodePlayHead() == nullptr)
        return false;
    // Only the play head: the transport's stored position stays the record position (performRecord reads it).
    recordStart.playHeadPlaced = true;
    const auto start = std::chrono::steady_clock::now();
    recordStart.placeWaitTimedOut = !movePlayHeadTo (recordPlayHeadStart (edit, transport.getPosition()));
    recordStart.placeWaitMs =
        std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
    return true;
}

bool PlaybackController::movePlayHeadTo (tracktion::TimePosition position)
{
    auto* context = edit.getTransport().getCurrentPlaybackContext();
    if (context == nullptr || context->getNodePlayHead() == nullptr)
        return true;
    context->postPosition (position, std::nullopt);
    const auto sampleRate = edit.engine.getDeviceManager().getSampleRate();
    const auto oneSample = sampleRate > 0.0 ? 1.0 / sampleRate : 0.0;
    return waitForAudioThread (
        [&]
        {
            return !context->getPendingPositionChange().has_value() &&
                   std::abs ((context->getPosition() - position).inSeconds()) <= oneSample;
        },
        "apply the play head position");
}

bool PlaybackController::waitForPostedPlay()
{
    auto* context = edit.getTransport().getCurrentPlaybackContext();
    if (context == nullptr)
        return true;
    // Until the audio thread has started the play head (EditPlaybackContext: it clears the pending flag, then starts
    // the play head): in between, neither says "playing".
    return waitForAudioThread ([&] { return !context->isPlayPending() && context->isPlaying(); },
                               "start the posted play", &recordStart.playWaitMs);
}

bool PlaybackController::waitForAudioThread (const std::function<bool()>& done, const char* what,
                                             double* waitedMs) const
{
    // Bounded like Tracktion's own EditPlaybackContext::blockUntilSyncPointChange(): without audio blocks (no
    // device, a stalled device) this gives up and Tracktion's behaviour is unchanged. That includes Tracktion's
    // DeviceManager being suspended right after a device (re)start until its prepareToStart runs on the message
    // thread (no block reaches the contexts): the waits then take their full time, which is bounded (re-review R3).
    if (edit.engine.getDeviceManager().deviceManager.getCurrentAudioDevice() == nullptr)
        return true;
    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + std::chrono::milliseconds (maxAudioThreadWaitMs);
    bool ok = done();
    while (!ok && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for (std::chrono::microseconds (100));
        ok = done();
    }
    const auto waited = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
    if (waitedMs != nullptr)
        *waitedMs = waited;
    if (!ok)
        juce::Logger::writeToLog (juce::String ("Vibe DAW: warning: record start: the audio thread did not ") + what +
                                  " within " + juce::String (maxAudioThreadWaitMs) + " ms");
    return ok;
}

void PlaybackController::noteRecordStartState()
{
    auto& devices = edit.engine.getDeviceManager();
    auto* context = edit.getTransport().getCurrentPlaybackContext();
    if (context == nullptr || devices.deviceManager.getCurrentAudioDevice() == nullptr)
        return;
    const juce::ScopedLock audioCallback (devices.deviceManager.getAudioCallbackLock());
    auto* playHead = context->getNodePlayHead();
    if (playHead == nullptr)
        return;
    auto& report = recordStart;
    report.sampleRate = devices.getSampleRate();
    report.blockSize = devices.getBlockSize();
    report.streamTime = devices.getCurrentStreamTime();
    report.playing = playHead->isPlaying();
    report.referenceStart = playHead->getReferenceSampleRange().getStart();
    const auto unlooped = playHead->referenceSamplePositionToTimelinePositionUnlooped (report.referenceStart);
    report.playheadSample = playHead->getPosition();
    report.playoutSyncSample = playHead->getPlayoutSyncPosition();
    // Speed 1 while playing: position = playout sync + (reference - reference sync).
    report.referenceSyncSample = report.referenceStart - (unlooped - report.playoutSyncSample);
}

void PlaybackController::playFrom (tracktion::TimePosition position, std::optional<double> startBeats)
{
    edit.getTransport().setPosition (position);
    const bool starting = !isRunning();
    begin (position);
    if (startBeats)
        playbackStartBeats = *startBeats;
    else if (starting)
        playbackStartBeats = toBeats (edit, edit.getTransport().getPosition());
}

void PlaybackController::keepLoopPosition (tracktion::TimePosition position)
{
    // With the loop on, performPlay() moves a position within 0.1 s of the loop end to the loop start. Put it back
    // right away: while playing, setPosition() only clamps into the loop range. Both positions are posted to the
    // play head (one pending slot, the audio thread applies the latest at its next block); a start does it under the
    // audio callback lock, so no audio block runs between the two posts.
    auto& transport = edit.getTransport();
    const auto loop = transport.getLoopRange();
    if (transport.isPlaying() && transport.looping.get() && position >= loop.getStart() && position < loop.getEnd() &&
        transport.getPosition() != position)
        transport.setPosition (position);
}

void PlaybackController::stop()
{
    const bool requested = playRequested;
    endPlayRequest();

    auto& transport = edit.getTransport();
    if (!transport.isPlaying())
    {
        // T-207: the brake stopped the play head, and Tracktion's timer noticed before this command could run. It
        // leaves the stored position up to one tick behind the play head.
        const auto brake = playbackBrake (edit.engine);
        auto* const context = transport.getCurrentPlaybackContext();
        if (requested && brake != nullptr && brake->isEngaged() && context != nullptr &&
            context->getNodePlayHead() != nullptr)
            transport.setPosition (context->getPosition());
        return;
    }

    // Stop first, then read where the play head stopped. TransportControl::stop() freezes the play head at the
    // position of the block the audio thread is in at that moment, which can be a block later than any position
    // read before stopping. Tracktion's transport timer later copies the (frozen) play-head position into the
    // stored position, so the stored position must be exactly the frozen one: otherwise transport.get would
    // report a position one block later than transport.stop did, ~200 ms after the stop.
    const auto positionBeforeStop = playheadTime (edit);
    transport.stop (false, false);

    // The play head stays put now (its speed is 0) until something moves it. Without a play head (no playback
    // context) nothing copies a play-head position, and the last read is the best we have.
    const auto stoppedAt = [&]
    {
        if (auto* context = transport.getCurrentPlaybackContext())
            if (context->getNodePlayHead() != nullptr) // getPosition() needs one
                return context->getPosition();
        return positionBeforeStop;
    }();

    // TransportControl's stored position trails the play head by up to one of its timer ticks; store the exact
    // position where playback stopped. (setPosition() also posts it to the play head, where it changes nothing.)
    transport.setPosition (stoppedAt);
}

void PlaybackController::stopAndReturn (bool wasRunning)
{
    const bool returnToStart = wasRunning || isRunning();
    // Stop first, then move: the move is posted to a play head that is already stopped, so nothing sounds from the
    // new position. stop() leaves the stored position equal to the play head (ADR-048), so the move is never
    // mistaken for "no change" by Tracktion.
    stop();
    setPlayheadBeats (edit, returnToStart ? playbackStartBeats : 0.0);
}

void PlaybackController::rememberStart()
{
    if (!isRunning())
        playbackStartBeats = toBeats (edit, edit.getTransport().getPosition());
}

bool PlaybackController::isRunning() const
{
    return playRequested || edit.getTransport().isPlaying();
}

void PlaybackController::endPlayRequest()
{
    playRequested = false;
    failedRestarts = 0;
    stopTimer();
}

void PlaybackController::keepPlaying()
{
    if (!playRequested || isSuspended())
        return;
    if (const auto brake = playbackBrake (edit.engine); brake != nullptr && brake->isEngaged())
        return; // T-207: a stop is waiting for its turn

    if (isActuallyPlaying (edit))
    {
        failedRestarts = 0;
        return;
    }

    auto& transport = edit.getTransport();

    // Deliberate stops by engine code: rendering (Tracktion's Edit::ScopedRenderStatus frees the playback
    // context, vibe::renderToWav does too) detaches the Edit from the device. Tracktion's own rebuilds
    // (MIDI rescan, restartAllTransports) always leave a playback context behind, so a missing context means
    // somebody wanted the Edit off the device: do not re-attach it.
    if (edit.isRendering() || transport.getCurrentPlaybackContext() == nullptr)
    {
        endPlayRequest();
        return;
    }

    // Tracktion stops at the end of the timeline; that is a real stop.
    if (transport.getPosition() >= tracktion::Edit::getMaximumEditEnd() ||
        playheadTime (edit) >= tracktion::Edit::getMaximumEditEnd())
    {
        endPlayRequest();
        return;
    }

    // Tracktion refuses to start (performPlay() returns early, e.g. !edit.shouldPlay() or a loop shorter than
    // 10 ms in an Edit from elsewhere): do not retry forever.
    if (failedRestarts >= maxConsecutiveRestarts)
    {
        juce::Logger::writeToLog ("Vibe DAW: playback could not be restarted after " +
                                  juce::String (maxConsecutiveRestarts) + " attempts; transport stopped");
        endPlayRequest();
        if (transport.isPlaying())
            transport.stop (false, false);
        return;
    }

    ++restarts;
    ++failedRestarts;

    // The play head stopped but Tracktion's transport timer may not have noticed yet; stop the transport the
    // way that timer would (TransportControl::timerCallback()), so that play() starts it again. The position
    // stays where Tracktion left it (also in the last 0.1 s of the loop, see keepLoopPosition()).
    if (transport.isPlaying())
        transport.stop (false, false);
    const auto position = transport.getPosition();
    allocatePlaybackContext (edit);
    startTransport (position);

    if (isActuallyPlaying (edit))
        failedRestarts = 0;
}
void PlaybackController::timerCallback()
{
    keepPlaying();
}
} // namespace vibe::model
