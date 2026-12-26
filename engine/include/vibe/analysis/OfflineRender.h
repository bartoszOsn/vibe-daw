#pragma once

#include "vibe/BackgroundTask.h"
#include "vibe/model/ClipWarp.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace vibe::model
{
class Project;
}

namespace vibe
{
/** Settings for an offline render to WAV. */
struct RenderOptions
{
    /** Output sample rate in Hz. Default 48 kHz. */
    double sampleRate = 48000.0;

    /** WAV bit depth: 16 or 24 (integer PCM) or 32 (IEEE float). Default 32-bit float, so the
        analysis ("ears") sees levels above 0 dBFS unclipped and no dither noise is added. */
    int bitDepth = 32;

    /** Processing block size in samples (does not change the result length). */
    int blockSize = 512;

    /** Include the master chain (master devices, master volume and pan). False renders the plain sum of the
        tracks (analysis renders of single tracks, T-059). */
    bool useMasterPlugins = true;
};

/** Outcome of an offline render. No exceptions: check ok / error. */
struct RenderResult
{
    bool ok = false;
    std::string error; ///< Human-readable reason when ok == false.
    /** T-132: set if it failed only because warped clips are still being stretched for longer than a render waits. */
    std::optional<model::PendingStretch> pendingStretch;
    juce::File file;             ///< The written WAV file (when ok).
    std::int64_t numSamples = 0; ///< Length of the written file in samples per channel.
    double sampleRate = 0.0;     ///< Sample rate of the written file.
    int numChannels = 0;         ///< Always 2 (stereo master) when ok.
};

/**
    T-213: one offline render of an Edit that nothing else uses (a copy of the project, analysis::RenderCopy), on a
   thread of its own. The message thread only does short steps for it, so commands, playback and the window go on. The
   threads that render have normal priority, unlike those of live playback (local patch, cmake/Dependencies.cmake).

    Create and destroy on the message thread; destroy it before the Edit, and after the thread that called run() has
    ended or returned from it.
*/
class OfflineRender final
{
public:
    OfflineRender();
    ~OfflineRender();
    OfflineRender (const OfflineRender&) = delete;
    OfflineRender& operator= (const OfflineRender&) = delete;

    /** Renders as renderToWav() does; the Edit must have no playback context, and the stretched audio of its warped
        clips must be ready. On the task's thread (a juce::Thread). Throws TaskCancelled; `destination` is gone then. */
    [[nodiscard]] RenderResult run (tracktion::Edit& edit, tracktion::TimeRange range, const juce::File& destination,
                                    const RenderOptions& options, const TaskControl& control);

private:
    struct Session;
    std::unique_ptr<Session> session; ///< what only the message thread may destroy
};

/**
    Renders the master output of an Edit over a time range into a stereo WAV file, offline
    (faster than real time, no audio device needed).

    - The file is exactly round (range length * sampleRate) samples long; silent (empty) edits
      render to an all-zero file instead of failing.
    - Any playback context of the Edit is stopped and released first (rendering cannot share the
      graph with live playback).
    - Must be called on the JUCE message thread. Blocks until the render has finished by running
      a nested message dispatch loop, so other queued messages (timers, async callbacks, RPC
      requests) can execute during the call.
    - Callers must ensure that nothing mutates or deletes the Edit while the render runs. The
      command layer / RPC server (T-007) must serialize commands around a render (no re-entrant
      command execution during this call).
    - T-132: first waits for the stretched audio of warped clips (model::WarpedAudioHold).
    - If the message loop is asked to quit during the call, the render is cancelled and fails.
*/
[[nodiscard]] RenderResult renderToWav (tracktion::Edit& edit, tracktion::TimeRange range,
                                        const juce::File& destination, const RenderOptions& options = {});

/**
    renderToWav() for the open project: suspends the project's PlaybackController for the duration of the render
    (model::PlaybackController::ScopedSuspend), so playback cannot be restarted while the Edit is rendered.
    Like an export in Ableton Live, a render stops playback: afterwards the transport is stopped, the play
    request is cleared and the playhead stays where playback stopped. Use this overload for project Edits.
*/
[[nodiscard]] RenderResult renderToWav (model::Project& project, tracktion::TimeRange range,
                                        const juce::File& destination, const RenderOptions& options = {});
} // namespace vibe
