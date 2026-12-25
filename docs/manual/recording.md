# Recording

![A recording in progress](images/recording.png)

## Before the first recording

Open **Options > Preferences…** and choose your input device. For a MIDI keyboard, check that it is ticked in the list of
MIDI inputs. See [Preferences](preferences.md).

## Record a microphone or an instrument

1. Add an **audio track**.
2. In the track header, choose the **input**, for example 1 for a microphone, or 1/2 for a stereo source.
3. Click the round **arm** button.
4. Put the playhead where the recording should begin.
5. Press **F9** or the **Record** button in the top bar.
6. Press **F9** again to finish. The playhead stays at the end of the take. **Stop** also finishes, and goes back to the
   start.

The recording becomes a clip on the track. If there already was a clip in that range, the new one replaces it there.
**Ctrl+Z** removes the take and brings the old clip back.

## Record a MIDI keyboard

This works the same way on a **MIDI track** that has an [instrument](instruments.md). As input, choose your keyboard or
**All MIDI inputs**. You can correct the notes later in the [piano roll](piano-roll.md), for example with
**Quantize**.

## Hear yourself

The second list in the header is the **monitor**:

| Setting | You hear the input |
|---|---|
| **Auto** | while the track is armed |
| **In** | always |
| **Off** | never. It is still recorded |

Use headphones when you record with a microphone, otherwise it picks up the speakers and may howl. If you hear yourself with a
delay, choose a smaller buffer in the [Preferences](preferences.md#latency), or set the monitor to **Off** and use the
direct monitoring of your audio interface.

## Good to know

- **Count-in**: choose 1 or 2 bars in the top bar to have time to get ready.
- You can arm several tracks and record them at once.
- Recording does not work while the song **Loop** is on. Switch it off first.
- Your latency is compensated, so takes land where you played them.
