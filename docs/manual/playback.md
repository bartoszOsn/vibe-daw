# Playback

![The top bar](images/transport-bar.png)

From left to right: tempo, time signature, **Play**, **Stop**, **Loop**, **Record**, position, **Metronome**, count-in and
the [A/B button](versions.md).

## Play, pause and stop

- **Play** starts at the playhead, the vertical line in the arrangement. The button then turns into **Pause**, which stops
  at the current place. **Space** does the same.
- **Stop** goes back to where playback started. Press **Stop** again to go to the beginning of the song.
- Click the bar numbers above the tracks to move the playhead.

The position is shown as bars.beats.sixteenths. 5.1.1 is the beginning of bar 5.

The play, stop and record buttons of many MIDI keyboards work too. See
[Preferences](preferences.md#midi-inputs).

## Tempo and time signature

Click the number, type a new one and press **Enter**. **Esc** cancels.

- **Tempo**: 20 to 999 BPM. Decimals such as 92.5 are possible.
- **Time signature**: for example 4/4, 3/4 or 6/8.

Both apply to the whole song. MIDI clips follow a new tempo. Audio clips keep their own speed, unless they are
[warped](clips.md#audio-and-the-tempo-warp).

## Loop a part of the song

1. Drag in the thin strip above the bar numbers, across the part that should repeat.
2. Switch on **Loop** in the top bar.

To change the range, drag one of the small tabs at its ends. **Alt** + drag moves the whole range. Playback that starts
before the range runs into it and then stays there. If you start behind the range, playback jumps to its beginning.

This loop repeats a part of the *song*. To repeat a single clip, see [looped clips](clips.md#looped-clips).

## Metronome and count-in

The **Metronome** button switches the click on and off. The click is never in an exported file.

The list next to it sets the **count-in**: 1 or 2 bars of clicks before a [recording](recording.md) begins. You hear the
count-in even when the metronome is off.
