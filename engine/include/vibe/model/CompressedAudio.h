#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <chrono>

namespace vibe::model
{
/** Longest a start of playback waits for compressed audio: hardly noticeable after a click. */
inline constexpr std::chrono::milliseconds maxCompressedAudioWait{100};

/**
    T-193: gives the FLAC clips that sound at `position` a moment to be ready to play from there.

    Tracktion decompresses a FLAC file into memory, from its start to its end, on a thread of its own, once a playback
    graph uses it. The first 65536 samples are there as soon as the graph is built. A clip that plays a later part of
   the file is silent until the thread gets there. This waits for the first half second behind `position` of every such
   clip, at most `maxWait` in total. A clip that needs longer starts late, as silence (ADR T-123-6), and is not waited
   for any further. Returns whether everything was ready.

    Call after allocatePlaybackContext() (Transport.h). WAV and AIFF files need no wait: they are opened when the
    graph is built (cmake/Dependencies.cmake, T-193). That includes the stretched copy that a warped clip plays; until
    the copy is ready, a warped FLAC clip plays its own file and is waited for like any other. Message thread.
*/
bool waitForCompressedAudio (tracktion::Edit& edit, tracktion::TimePosition position,
                             std::chrono::milliseconds maxWait = maxCompressedAudioWait);
} // namespace vibe::model
