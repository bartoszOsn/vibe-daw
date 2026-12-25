# Troubleshooting

When something could not be done, the reason is in the status bar at the bottom of the window.

## I hear nothing

1. Do the meters in the track headers move while the song plays?
   - **No:** does the MIDI track have an [instrument](instruments.md)? A Sampler without samples is silent. Is the track muted,
     or is another one soloed? Is the playhead before or on a clip?
   - **Yes:** the sound is there, but goes to the wrong place. Open **Options > Preferences…** and choose the right
     output.
2. If the Preferences say "nothing is audible", no audio device could be opened. Close other music programs, click
   **Rescan** and choose your device.

## Playback crackles

Choose a larger **buffer size** in the [Preferences](preferences.md#latency). Switch off devices that need a lot of computing
power, and close other programs.

## Recording does not start

| Message | What to do |
|---|---|
| "Nothing to record: arm a track…" | Choose an input in the track header, then click the round arm button |
| "Loop recording is not supported…" | Switch off **Loop** in the top bar |

If your input is not in the list, choose the input device in the [Preferences](preferences.md) first. On Windows, also check
that desktop apps may use the microphone (Windows settings, **Privacy & security > Microphone**).

## My plugin is missing

- Vibe DAW loads VST3 plugins only. Did you install that format?
- Click **Rescan plugins** at the bottom of the [browser](devices.md#the-browser).
- Is it in the standard folder, `C:\Program Files\Common Files\VST3`? An AI agent can add another folder: "Scan
  D:\Plugins for VST3 plugins."

## A clip cannot be moved or made longer

Clips on one track cannot overlap, and an audio clip cannot be longer than its file. Make room first, or use another track.

## The AI agent does not find Vibe DAW

- Is Vibe DAW open? The agent works in the running app.
- Is Node.js 22.12 or newer installed? `node --version` in a terminal shows it.
- Did you completely quit and restart the AI program after changing its settings?
- Does **Connect AI** show a warning about the port? Then another program used the usual port when Vibe DAW started. Close
  it, restart Vibe DAW and copy the settings again.
- Did you move the Vibe DAW folder, for example with a new test build? Copy the settings again, because they contain
  the path.

## The app closed unexpectedly

Start it again. If there was unsaved work, it offers to [recover it](projects.md#after-a-crash).

## Report a problem

Write down what you did, what you expected and what happened instead, together with the version from the **Help** menu,
and open an [issue on GitHub](https://github.com/bartoszOsn/vibe-daw/issues).
