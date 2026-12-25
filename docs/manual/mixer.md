# Mixer

Open the **Mixer** tab in the bottom panel, or press **Ctrl+Alt+M**.

![The mixer](images/mixer.png)

Every track has a strip. The return tracks follow, and the **master**, through which the whole song runs, is at the end. The
volume, pan, mute and solo controls are the same as in the track headers.

- **Volume**: up to +6 dB. Double-click it for 0 dB, or click the number to type a value.
- **Pan**: from 50L (left) through C (centre) to 50R (right).
- **Meter**: the current level of the track. If the master goes above 0 dB, the export will be distorted; turn
  the tracks down.
- **FX**: shows the devices of this track in the **Detail** tab. The number says how many there are.

## Sends and return tracks

With a send, a track gives a part of its sound to a return track. That way, several tracks can use the same reverb:

1. Click **Add return track**.
2. Click **FX** on the new strip and add a [Reverb](effects.md#reverb) with **Mix** at 100%.
3. Turn up the send knob on the tracks that should have reverb.

The knobs are labelled A, B, and so on, in the order of the return tracks. The volume of the return track then sets the
reverb for the whole song.

## A simple way to start a mix

1. Pull all faders down.
2. Bring up the most important track, often the drums or the vocal, to about -6 dB.
3. Add the others one by one, until each can be heard without covering the rest.
4. Pan tracks that get in each other's way to different sides. Keep the bass, the kick and the lead vocal in the centre.
5. Use the [EQ](effects.md#eq) for what still sounds crowded.

You can also ask an [AI agent](ai-agent.md) to listen to the mix and tell you what it would change.
