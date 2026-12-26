#pragma once

#include "vibe/model/Clips.h"
#include "vibe/model/LiveChanges.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <vector>

namespace vibe::model
{
/**
    Audio clip properties and edits (T-022): gain, fades, source offset, duplicate and split.

    Units: commands use beats. Tracktion stores an audio clip's offset into its source and its fade lengths in
    seconds; they are converted with the tempo at the clip (the project has a single tempo), reported rounded with
    roundBeats(). Gain is stored in dB (Tracktion IDs::gain, played through the clip's LiveClipLevel).

    Like the helpers in Clips.h, mutating functions record their changes in the Edit's UndoManager and do not
    validate their arguments (command handlers do). Message thread only.
*/

/** Range of clip.setGain in dB (Tracktion itself accepts -100..+24). */
inline constexpr double minClipGainDb = -70.0;
inline constexpr double maxClipGainDb = 24.0;

/** Marks every audio clip of `edit` to play its file directly (no proxy file), without recording undo actions.
    New clips get this from the engine's clip defaults (EngineHost); this covers Edits loaded from disk. With a
    proxy, Tracktion v3.2.0 plays audio 2 samples late with an onset glitch (see EngineHost.cpp). */
void useDirectAudioPlayback (tracktion::Edit& edit);

/** The clip gain in dB (0 if never set). */
[[nodiscard]] double clipGainDb (const tracktion::WaveAudioClip& clip);

/** Sets the clip gain in dB (caller checks the range). */
void setClipGainDb (tracktion::WaveAudioClip& clip, double gainDb, ChangeMode mode = ChangeMode::undoable);

/** Beats per second at the clip's start (the factor between the clip's seconds-based values and beats). */
[[nodiscard]] double beatsPerSecondAt (tracktion::Clip& clip);

/** Song time the clip's whole source file takes, in seconds: its length, stretched if the clip is warped (T-132,
    ClipWarp.h), or the end of the file if warp markers let it begin later or earlier (T-134); nullopt if the file
   cannot be read. */
[[nodiscard]] std::optional<double> sourceLengthSeconds (tracktion::WaveAudioClip& clip);

/** Offset of the clip start into its source, in beats (unrounded). */
[[nodiscard]] double offsetBeats (tracktion::WaveAudioClip& clip);

/** Sets the offset into the source to `beats` and, if `newLengthBeats` is given, the clip length. One position
    change. */
void setOffset (tracktion::WaveAudioClip& clip, double beats, std::optional<double> newLengthBeats);

/** Fade lengths in beats as they play (Tracktion scales stored fades down proportionally if they do not fit the
    clip), unrounded. */
struct FadeBeats
{
    double in = 0.0;
    double out = 0.0;
};
[[nodiscard]] FadeBeats fadeBeats (tracktion::WaveAudioClip& clip);

/** Stores the fade lengths (beats; the caller checks in + out <= clip length). The fade curve stays Tracktion's
    default (linear). */
void setFades (tracktion::WaveAudioClip& clip, const FadeBeats& fades, ChangeMode mode = ChangeMode::undoable);

/** T-101: where the clip gain and the fades are stored, for gestures (LiveChanges.h). */
[[nodiscard]] StoredValue clipGainValue (tracktion::WaveAudioClip& clip);
[[nodiscard]] std::vector<StoredValue> fadeValues (tracktion::WaveAudioClip& clip);

/** Audio clip fades as stored (unscaled, in beats at the clip-start tempo), taken before a tempo map change so
    restoreFadeBeats() can keep them the same length in beats afterwards (T-094). */
struct StoredFadeBeats
{
    tracktion::WaveAudioClip::Ptr clip;
    FadeBeats beats;
    double beatsPerSecond = 0.0;
};

/** The stored fades of every audio clip of `edit` that has a fade. */
[[nodiscard]] std::vector<StoredFadeBeats> storedFadeBeats (tracktion::Edit& edit);

/** After a tempo map change: rewrites the stored fade seconds of each clip whose tempo changed so its fades have
    the same length in beats as before (recorded in the Edit's UndoManager, in the tempo change's transaction).
    Tracktion stores fades in seconds and its tempo remapper leaves them unchanged. */
void restoreFadeBeats (const std::vector<StoredFadeBeats>& fades);

/** Copies `source` (state: file, offset, gain, fades, name, colour, mute) onto `target` (an audio track, may be
    the source's own track) starting at `startBeats`, keeping its length. Returns nullptr if Tracktion refused. */
tracktion::WaveAudioClip::Ptr duplicateAudioClip (tracktion::WaveAudioClip& source, tracktion::AudioTrack& target,
                                                  double startBeats);

/** Splits `clip` at the song position `beat` (strictly inside the clip): `clip` ends at `beat` and keeps its
    fade-in (shortened to fit) without fade-out; a new clip from `beat` to the old end plays the rest of the same
    source (offset advanced by the first part's length) with the old fade-out (shortened to fit) and no fade-in.
    Returns the new clip, or nullptr if Tracktion refused. */
tracktion::WaveAudioClip::Ptr splitAudioClip (tracktion::WaveAudioClip& clip, double beat);

/** Moves the clip's start to the song position `startBeats` (before its end) while its end and the audio's song
    position stay put: the offset into the source changes by the same amount (the caller checks it stays >= 0).
    Stored fades are unchanged (Tracktion scales them down if they no longer fit, as after a resize). One position
    change. */
void setAudioClipStart (tracktion::WaveAudioClip& clip, double startBeats);
} // namespace vibe::model
