# Preferences

Open them with **Options > Preferences…** or **Ctrl+,**. They belong to your computer, not to the project. Changes apply at
once.

![The Preferences window](images/preferences.png)

## Audio

| Setting | What to choose |
|---|---|
| **Driver type** | How the app talks to your audio hardware. If your audio interface has an **ASIO** driver, that is the best choice on Windows |
| **Output device**, **Input device** | Your speakers or headphones, and your microphone or audio interface. With some drivers, such as ASIO, there is one **Audio device** for both |
| **Use the device's inputs** | Must be ticked if you want to record with such a device |
| **Sample rate** | 44.1 or 48 kHz is right for most music |
| **Buffer size** | See [Latency](#latency) |

If you have just plugged something in, click **Rescan**.

### Latency

Latency is the delay between playing and hearing. The window shows it in milliseconds.

- **When recording or playing live:** choose a small buffer, for example 128 or 256.
- **When mixing, or if playback crackles:** choose a larger one, for example 512 or 1024.

## MIDI inputs

Tick the keyboards that you want to play and [record](recording.md).

**Controller** is for the play, stop and record buttons of a keyboard. Many keyboards appear twice in the list: one entry for the keys, and
one, often with "DAW", "MCU" or "MIDIIN2" in its name, for the buttons. The second one should be ticked as **Controller**.
Vibe DAW recognises common models by itself. If the buttons do nothing, tick the box yourself. An entry that is a controller plays no notes.
