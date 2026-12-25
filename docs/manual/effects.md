# Effects

Six effects are built in. All of them show what they do to the sound, and you can drag the points in the graphs. How to
add them, type values and reset them is described in [Devices and plugins](devices.md).

## EQ

Makes frequency ranges louder or quieter.

![The EQ on a vocal](images/eq.png)

There are four bands: a **low shelf** for everything below its frequency, two **mids** for the area around theirs, and a
**high shelf** for everything above. Drag a point sideways for the frequency and up or down for the gain. The mouse wheel
over a point changes **Q**, the width of the band. While the song plays, you see the live spectrum behind the curve.

*Try it:* if a vocal sounds muffled, lower a mid band around 300 to 500 Hz by a few dB.

## Compressor

Makes loud moments quieter, so that a track stays more even.

![The Compressor](images/compressor.png)

- **Threshold**: from which level it works. Drag the point on the curve sideways.
- **Ratio**: how much it turns down what is above. Drag the point at the right end down for more.
- **Attack** and **Release**: how fast it reacts and lets go.
- **Makeup**: raises the result again.

The dot on the curve is the current level. The graph next to it shows by how much the sound was turned down in the last
seconds. 3 to 6 dB is a good start for a vocal.

**Sidechain:** the compressor can also react to *another* track, for example to make the bass dip with every kick. For now
an [AI agent](ai-agent.md) sets this up: "Duck the bass with the kick."

## Filter

Removes high frequencies (**low-pass**) or low ones (**high-pass**).

![The Filter](images/filter.png)

Drag the point sideways for the **cutoff** and up for the **resonance**. A cutoff that moves slowly through
[automation](automation.md) is a classic build-up.

## Delay

Repeats the sound as an echo.

![The Delay](images/delay.png)

- **Sync** on: the echoes follow the tempo. Choose a note value from 1/1 to 1/32, also dotted or triplet.
- **Sync** off: you set the time in milliseconds.
- **Feedback**: how many echoes there are.
- **Mix**: 0% is only the original, 100% only the echo.

## Reverb

Puts the sound into a room.

![The Reverb](images/reverb.png)

- **Size**: how long the reverb lasts.
- **Damping**: how quickly the high frequencies fade. More damping sounds warmer.
- **Width**: how wide it is in stereo.
- **Mix**: 0% is only the original, 100% only the reverb.

Reverb is often put on a [return track](mixer.md#sends-and-return-tracks) with **Mix** at 100%, so that several tracks
share one room.

## Chorus

Adds slightly wavering copies, which makes a sound wider and softer.

![The Chorus](images/chorus.png)

**Rate** is the speed of the wavering, **Depth** its strength, and **Mix** the share of the effect.
