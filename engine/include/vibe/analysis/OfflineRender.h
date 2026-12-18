#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <cstdint>
#include <string>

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
};

/** Outcome of an offline render. No exceptions: check ok / error. */
struct RenderResult
{
    bool ok = false;
    std::string error;           ///< Human-readable reason when ok == false.
    juce::File file;             ///< The written WAV file (when ok).
    std::int64_t numSamples = 0; ///< Length of the written file in samples per channel.
    double sampleRate = 0.0;     ///< Sample rate of the written file.
    int numChannels = 0;         ///< Always 2 (stereo master) when ok.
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
*/
[[nodiscard]] RenderResult renderToWav (tracktion::Edit& edit, tracktion::TimeRange range,
                                        const juce::File& destination, const RenderOptions& options = {});
} // namespace vibe
