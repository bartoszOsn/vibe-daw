// Vibe DAW patch (T-132), see cmake/Dependencies.cmake. Pasted in front of Tracktion's
// playback/graph/tracktion_EditNodeBuilder.cpp in the build tree and #included by engine/model/ClipWarp.cpp, which
// defines the function, and engine/model/CompressedAudio.cpp (T-193). No include guard is needed: each file includes it
// once.

/** What an audio clip plays: a file, the file seconds per song second, and the loop as WaveNodeRealTime takes it
    (start in file seconds, length in song seconds; empty = not looped). */
struct VibeWarpedPlayback
{
    tracktion::engine::AudioFile file;
    double speedRatio = 1.0;
    tracktion::TimeRange loopRange;
};

/** Message thread, while a playback or render graph is built or about to start. */
VibeWarpedPlayback vibeWarpedPlayback (tracktion::engine::AudioClipBase&);
