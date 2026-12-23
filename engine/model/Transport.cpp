#include "vibe/model/Transport.h"

#include "vibe/audio/NullAudioDevice.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Metronome.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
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
    via the clips' state), audio clip fade lengths (restoreFadeBeats, recorded likewise) and the playhead (not
    project state, not recorded). The loop follows through LoopTimeSync. */
template <typename Change>
void changeTempoMapKeepingBeats (tracktion::Edit& edit, Change&& change)
{
    const auto playheadBeats = toBeats (edit, playheadTime (edit));

    const auto fades = storedFadeBeats (edit);
    tracktion::EditTimecodeRemapperSnapshot snapshot;
    snapshot.savePreChangeState (edit);
    change();
    snapshot.remapEdit (edit); // also calls TempoSequence::updateTempoData()
    restoreFadeBeats (fades);  // Tracktion keeps fades in seconds; keep them in beats (T-094)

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
    edit.getTransport().setPosition (toTime (edit, std::max (0.0, beats)));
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

PlaybackController::PlaybackController (tracktion::Edit& editToControl)
    : edit (editToControl)
{
}

PlaybackController::~PlaybackController()
{
    stopTimer();
    if (edit.getTransport().isPlaying())
        edit.getTransport().stop (false, true);
}

void PlaybackController::play()
{
    if (isSuspended())
        return; // engine code has the Edit detached from the device on purpose (e.g. an offline render)

    playRequested = true;
    failedRestarts = 0;
    auto& transport = edit.getTransport();
    if (!transport.isPlaying())
    {
        transport.ensureContextAllocated();
        transport.play (false);
    }
    startTimer (keepPlayingIntervalMs);
}

void PlaybackController::record()
{
    if (isSuspended())
        return;

    playRequested = true;
    failedRestarts = 0;
    auto& transport = edit.getTransport();
    const bool placed = !transport.isPlaying() && placePlayHeadForRecord();
    transport.record (false);
    if (!transport.isRecording() && !transport.isPlaying())
    {
        // Tracktion refused before it touched the play head: undo the placement (re-review R1).
        if (placed)
            movePlayHeadTo (transport.getPosition());
        endPlayRequest();
        return;
    }
    waitForPostedPlay();
    startTimer (keepPlayingIntervalMs);
}

bool PlaybackController::placePlayHeadForRecord()
{
    auto& transport = edit.getTransport();
    auto* context = transport.getCurrentPlaybackContext();
    if (context == nullptr || context->getNodePlayHead() == nullptr)
        return false;
    // Only the play head: the transport's stored position stays the record position (performRecord reads it).
    movePlayHeadTo (recordPlayHeadStart (edit, transport.getPosition()));
    return true;
}

void PlaybackController::movePlayHeadTo (tracktion::TimePosition position)
{
    auto* context = edit.getTransport().getCurrentPlaybackContext();
    if (context == nullptr || context->getNodePlayHead() == nullptr)
        return;
    context->postPosition (position, std::nullopt);
    const auto sampleRate = edit.engine.getDeviceManager().getSampleRate();
    const auto oneSample = sampleRate > 0.0 ? 1.0 / sampleRate : 0.0;
    waitForAudioThread (
        [&]
        {
            return !context->getPendingPositionChange().has_value() &&
                   std::abs ((context->getPosition() - position).inSeconds()) <= oneSample;
        });
}

void PlaybackController::waitForPostedPlay()
{
    auto* context = edit.getTransport().getCurrentPlaybackContext();
    if (context == nullptr)
        return;
    // Until the audio thread has started the play head (EditPlaybackContext: it clears the pending flag, then starts
    // the play head): in between, neither says "playing".
    waitForAudioThread ([&] { return !context->isPlayPending() && context->isPlaying(); });
}

void PlaybackController::waitForAudioThread (const std::function<bool()>& done) const
{
    // Bounded like Tracktion's own EditPlaybackContext::blockUntilSyncPointChange(): without audio blocks (no
    // device, a stalled device) this gives up and Tracktion's behaviour is unchanged. That includes Tracktion's
    // DeviceManager being suspended right after a device (re)start until its prepareToStart runs on the message
    // thread (no block reaches the contexts): the waits then take their full time, which is bounded (re-review R3).
    if (edit.engine.getDeviceManager().deviceManager.getCurrentAudioDevice() == nullptr)
        return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (maxAudioThreadWaitMs);
    while (!done() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for (std::chrono::microseconds (100));
}

void PlaybackController::playFrom (tracktion::TimePosition position)
{
    edit.getTransport().setPosition (position);
    play();
    keepLoopPosition (position);
}

void PlaybackController::keepLoopPosition (tracktion::TimePosition position)
{
    // With the loop on, performPlay() moves a position within 0.1 s of the loop end to the loop start. Put it back
    // right away: while playing, setPosition() only clamps into the loop range. Both positions are posted to the
    // play head (one pending slot, the audio thread applies the latest at its next block), so the loop start does
    // not sound unless an audio block starts between the two posts.
    auto& transport = edit.getTransport();
    const auto loop = transport.getLoopRange();
    if (transport.isPlaying() && transport.looping.get() && position >= loop.getStart() && position < loop.getEnd() &&
        transport.getPosition() != position)
        transport.setPosition (position);
}

void PlaybackController::stop()
{
    endPlayRequest();

    auto& transport = edit.getTransport();
    if (!transport.isPlaying())
        return;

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
    transport.ensureContextAllocated();
    transport.play (false);
    keepLoopPosition (position);

    if (isActuallyPlaying (edit))
        failedRestarts = 0;
}
void PlaybackController::timerCallback()
{
    keepPlaying();
}
} // namespace vibe::model
