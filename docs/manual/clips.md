# Clips

Clips are the blocks on the timeline. A **MIDI clip** holds notes, an **audio clip** plays a part of an audio file.

![The arrangement with MIDI and audio clips](images/arrangement.png)

## Create a clip

- **MIDI**: double-click an empty place in the lane of a MIDI track. The new clip is one bar long. Double-click the clip to
  write notes in the [piano roll](piano-roll.md).
- **Audio**: drag one or more WAV, AIFF or FLAC files from the file manager onto an audio track. You can also right-click
  the track header and choose **Import audio…**. The file goes behind the last clip of the track.
- **Recording** also creates clips. See [Recording](recording.md).

## Edit clips

| To do this | Do that |
|---|---|
| Select | Click the clip. **Shift** or **Ctrl** + click adds more clips |
| Move | Drag the clip. A single clip can also go to another track of the same type |
| Make shorter or longer | Drag the left or right edge |
| Duplicate | **Ctrl+D**. The copy goes right behind the original |
| Split | Click the clip where you want the cut, then press **Ctrl+E** |
| Delete | **Delete** |

Moves and edges snap to the grid. Hold **Alt** while you drag to place them freely. **Esc** cancels a drag.

Clips on the same track cannot overlap. If a clip would land on another one, the change is refused and the status bar tells
you why.

When you drag the *left* edge of a MIDI clip to the right, the notes before the new start are removed. Notes behind the
*right* edge are kept, and they return when you make the clip longer again.

## Audio clips

Select an audio clip to see its handles.

![A selected audio clip with fades](images/audio-clip.png)

- **Fades**: drag the handle in the top left corner to the right for a fade-in, and the one in the top right corner to the
  left for a fade-out.
- **Gain**: drag the handle on the horizontal line up or down to make this clip louder or quieter. Hold **Shift** for small
  steps. Double-click it for 0 dB.

An audio clip cannot be longer than its file.

## Looped clips

A looped clip repeats its content for as long as the clip is. The arrow in the title shows how often, and small notches
mark each repeat.

![A one-bar drum loop above normal clips](images/looped-clip.png)

Make the clip longer by its right edge to get more repeats. The notes exist only once: change one, and you hear the change
in every repeat.

A looped clip cannot be split yet. Looping is, for now, switched on and off through an [AI agent](ai-agent.md): "Loop the drum clip up to bar 17."

## Audio and the tempo (warp)

Normally an audio clip keeps its speed when you change the tempo. A **warped** clip follows the tempo without changing its
pitch, so a 120 BPM drum loop also fits a song at 96 BPM.

For now this is available through an [AI agent](ai-agent.md): "Warp the drum loop, it was recorded at 120 BPM."
If you do not know the tempo, leave it out: Vibe DAW finds it in a recording with a clear beat. It may take half or double
the real tempo, and with pads, speech or an uneven rhythm it cannot find one. Then it helps to say the number.

After a change, the app needs a few seconds to stretch the audio. If you play the clip during that time, it is in time but
at the wrong pitch.

## Change the pitch of an audio clip

An audio clip can be made up to two octaves higher or lower. Its length and its timing stay the same, whether it is warped or
not. Small corrections in cents (hundredths of a semitone) are possible too, for a sample that is slightly out of tune.

For now this is available through an [AI agent](ai-agent.md): "Make the vocal sample three semitones higher." The new
sound takes a few seconds, longer for long clips. Until it is ready, you do not hear the new pitch yet.
