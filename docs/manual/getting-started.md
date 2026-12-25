# Getting started

## Install

Vibe DAW runs on Windows 10 and 11 (64-bit). There is also a macOS build, which gets less testing. There is no installer
yet. You download a test build from GitHub, for which you need a GitHub account:

1. Open the [CI runs of `develop`](https://github.com/bartoszOsn/vibe-daw/actions/workflows/ci.yml?query=branch%3Adevelop)
   and click the newest run with a green tick.
2. At the bottom of the page, under **Artifacts**, download `VibeDAW-windows-staging`. Test builds are kept for 14 days.
   If a run has no such file, take an older one.
3. Unzip it to any folder. Keep `Vibe DAW.exe` together with the folders next to it.
4. Double-click `Vibe DAW.exe`.

The app is not signed yet, so Windows may show "Windows protected your PC". Click **More info**, then **Run anyway**.

If no window appears, install the
[Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) ("Evergreen"). Current
Windows versions already have it.

## Your first loop

A new project is empty.

![An empty project](images/empty-project.png)

**1. Add drums.** Click **Add MIDI track**. In the browser on the left, double-click **Drum Synth**. It goes to the
selected track, and its panel opens at the bottom.

**2. Create a clip.** Double-click an empty place in the track's lane, near bar 1. You get a clip that is one bar long.

**3. Write a beat.** Double-click the clip to open the [piano roll](piano-roll.md). Double-click in the grid to add notes:

- **C2** is the kick. Put it on beats 1 and 3.
- **D2** is the snare. Put it on beats 2 and 4.
- **F#2** is the closed hi-hat. Put it on every half beat.

**4. Loop it.** Drag in the thin strip above the bar numbers, across the first bar. Then switch on the **Loop** button in
the top bar.

**5. Play.** Press **Space**. Press it again to pause. If you hear nothing, see
[Troubleshooting](troubleshooting.md#i-hear-nothing).

**6. Add a bass.** Click **Add MIDI track** again, double-click **Synth**, and choose the preset **Sub Bass** in
its panel. Create a clip and write a few low notes, for example around C2.

**7. Save.** Press **Ctrl+S** and choose a name.

## Where to go next

- Add more bars: select the clips and press **Ctrl+D** to [duplicate](clips.md) them.
- [Record](recording.md) your voice or a MIDI keyboard.
- Balance the tracks in the [mixer](mixer.md).
- [Connect an AI agent](ai-agent.md) and ask it for a chord progression, or for its opinion on your mix.
