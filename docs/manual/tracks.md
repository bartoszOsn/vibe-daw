# Tracks

![Track headers](images/track-headers.png)

| Type | Contains | Typical use |
|---|---|---|
| **MIDI track** | Notes that an instrument plays | Synth, drums, piano plugin |
| **Audio track** | Recordings and audio files | Vocals, guitar, samples |
| **Return track** | No clips; gets sound from other tracks | A reverb that several tracks share, see [Mixer](mixer.md#sends-and-return-tracks) |
| **Group** | Other tracks | All drums with one volume and common effects |

## Add a track

| Track | Button | Shortcut |
|---|---|---|
| MIDI | **Add MIDI track** | **Ctrl+Shift+T** |
| Audio | **Add audio track** | **Ctrl+T** |
| Return | **Add return track** | **Ctrl+Alt+T** |

A new MIDI or audio track appears below the selected track. A MIDI track is silent until you give it an
[instrument](instruments.md).

## Change tracks

Click a header to select the track. Its devices appear in the bottom panel.

- **Rename**: double-click the header, or press **F2** or **Enter**.
- **Reorder**: drag the header up or down, or press **Alt+↑** and **Alt+↓**.
- **Delete**: press **Delete**.
- Right-click the header for a menu:

![The menu of a track](images/track-menu.png)

## Controls in the header

- **M** mutes the track. **S** (solo) lets you hear only this track and other soloed ones.
- The round button **arms** the track for [recording](recording.md). The two lists next to the volume choose its input and
  whether you hear that input.
- The volume slider and the pan knob are the same as in the [mixer](mixer.md).
- The bar at the edge is the level meter.

## Groups, colours and copies of tracks

You can put tracks into a group, give a track another colour and duplicate a whole track. For now you do this
through an [AI agent](ai-agent.md), for example: "Put Kick, Snare and Hats into a group called Drums."

A group then has its own header, with volume, pan, mute, solo and effects for everything in it. When you move or delete the
group, its tracks go with it.
