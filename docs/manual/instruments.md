# Instruments

An instrument turns the notes of a MIDI track into sound. Vibe DAW has three, and you can add your own as
[VST3 plugins](devices.md#vst3-plugins).

## Synth

A synthesizer for basses, leads, pads and keys.

![The Synth panel](images/synth.png)

The quickest way to a sound is a preset: **Sub Bass**, **Acid Bass**, **Pluck**, **Soft Pad**, **Bright Lead**,
**Soft Keys** or **Wind**. **Init** is a plain starting point.

| Part | What it does |
|---|---|
| **Oscillators** | The raw sound. Each of the two has a waveform, an octave, a fine tuning (**Cents**) and a level. Detune one slightly against the other for a wider sound. **Noise** adds hiss |
| **Filter** | Takes away high or low frequencies. Drag the point sideways for the cutoff, and up for the resonance, which stresses the frequencies around the cutoff |
| **Envelopes** | How a note develops: **Attack** (how fast it starts), **Decay** and **Sustain** (what it falls to), **Release** (how long it fades after you let go). The amp envelope shapes the loudness, the filter envelope the cutoff |
| **Output** | The level of the synth |

**Env** sets how far the filter envelope opens the filter, in octaves. At 0, the filter envelope does nothing.

The synth plays up to 16 notes at once.

## Drum Synth

Eight drums that are made by synthesis, without samples.

![The Drum Synth panel](images/drum-synth.png)

| Drum | Note |
|---|---|
| Kick | C2 |
| Snare | D2 |
| Clap | D#2 |
| Closed hi-hat | F#2 |
| Low tom | A2 |
| Open hi-hat | A#2 |
| Cymbal | C#3 |
| High tom | D3 |

The notes follow the General MIDI standard, so most MIDI drum patterns fit. The closed hi-hat cuts off the open one, as on a
real drum kit.

There are six kits: **Analog Boom**, **Analog Punch**, **Acoustic Studio**, **Lo-Fi Dust**, **Hard Industrial** and
**Tight Minimal**. Each drum has its own settings, among them volume and pan.

## Sampler

Plays your own audio files from the keyboard: one sample over many keys, for example a piano note, or one sample per key,
as in a drum kit.

For now, samples are loaded through an [AI agent](ai-agent.md), for example: "Make a drum kit in the Sampler from the files in
C:\Samples\Kit 1." The Sampler is silent until it has samples. WAV, AIFF and FLAC files work, and they are copied into the
project.
