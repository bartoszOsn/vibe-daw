# Scenario m2-mix (milestone M2)

A real AI agent mixes a prepared project in Vibe DAW using only the MCP tools. The harness
(`tests/ai/run-scenario.sh m2-mix`) first builds the prepared project through MCP tools
(`tests/ai/setup.mjs m2-mix`, `tests/ai/lib/m2MixProject.mjs`), then sends the text of the "Prompt" section
below to the agent, then `node tests/ai/check.mjs m2-mix` checks the project in the engine. The checker rules
are in `tests/ai/CHECKERS.md` ("Checker m2-mix") and `tests/ai/lib/m2MixChecker.mjs`.

Only the "Prompt" section is sent to the agent. Keep it a natural user request: it must not name tools,
parameter ids or values, because the scenario tests whether the agent figures them out.

## Prepared project

A 4-bar loop at 96 BPM (loop on), saved as `<out>/setup/m2-mix.vibe`, with three MIDI tracks and no return
tracks:

| Track  | Instrument                                    | Clip                          | Volume | Pan    |
| ------ | --------------------------------------------- | ----------------------------- | ------ | ------ |
| Drums  | built-in Sampler (generated kick, snare, hat) | kick/snare backbeat, 8th hats | 0 dB   | centre |
| Bass   | built-in Synth                                | 8th-note roots A–F–C–G        | -3 dB  | centre |
| Chords | built-in Synth                                | Am–F–C–G whole-note triads    | 0 dB   | centre |

## Prompt

You are connected to Vibe DAW, a digital audio workstation, through its MCP tools (server "vibe-daw").
The engine has a project open with drums, bass and chords tracks. Work only with these tools.

Make the chords sit behind the drums: lower them, pan them slightly left, add a reverb return with a send
from the chords and an EQ cutting their low end.

When you are done, reply with a short summary of what you changed.

## Expected result (what the checker asserts)

- The "Chords" track's volume is below its initial 0 dB (not muted, not at -inf).
- Its pan is between -0.5 and -0.05 (slightly left).
- A return track (not muted) has an active built-in reverb, and the chord track sends to it at a level above
  -inf.
- The chord track has an active built-in EQ whose low shelf cuts (gain ≤ -1 dB at ≤ 500 Hz).
