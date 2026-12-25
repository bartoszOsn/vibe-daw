# Scenario m3-listen (milestone M3)

A real AI agent listens to a prepared mix with the analysis tools (its "ears") and fixes the most obvious
problem, using only the MCP tools. The harness (`tests/ai/run-scenario.sh m3-listen`) first builds the prepared
project through MCP tools (`tests/ai/setup.mjs m3-listen`, `tests/ai/lib/m3ListenProject.mjs`), which also
measures every track and writes the baseline `<out>/setup/m3-listen-baseline.json`; then it sends the text of
the "Prompt" section below to the agent; then `node tests/ai/check.mjs m3-listen --transcript <transcript>
--baseline <baseline>` checks the agent's tool calls and re-analyses the project in the engine. The checker
rules are in `tests/ai/CHECKERS.md` ("Checker m3-listen") and `tests/ai/lib/m3ListenChecker.mjs`.

Only the "Prompt" section is sent to the agent. It must not name the problem, the track, tools or values:
the scenario tests whether the agent finds the problem by listening.

## Prepared project

A 4-bar loop at 96 BPM (loop on), saved as `<out>/setup/m3-listen.vibe`, with four MIDI tracks, all centred,
no return tracks:

| Track | Instrument                                    | Clip                                 | Volume | Effects                           |
| ----- | --------------------------------------------- | ------------------------------------ | ------ | --------------------------------- |
| Drums | built-in Sampler (generated kick, snare, hat) | kick/snare backbeat, 8th hats        | -12 dB | none                              |
| Bass  | built-in Synth                                | 8th-note roots A–F–C–G               | -12 dB | none                              |
| Keys  | built-in Synth                                | Am–F–C–G whole-note low-mid voicings | -10 dB | built-in EQ: +9 dB at 300 Hz, Q 1 |
| Lead  | built-in Synth                                | quarter-note motif in the 5th octave | -14 dB | none                              |

"Keys" is the offending track. Measured alone (Linux Debug): Keys -19.5 LUFS with most energy in lowMid
250–500 Hz ("lowMid bump ... (muddy)"), Drums -29.5, Bass -33.4, Lead -35.5 LUFS; so Keys is about 10 dB
louder than the loudest other track. The full mix is -18.8 LUFS, true peak -2.4 dBTP (no clipping), and its
description names the lowMid bump as muddy.

## Prompt

You are connected to Vibe DAW, a digital audio workstation, through its MCP tools (server "vibe-daw").
The engine has a project open with a short loop on four tracks. Work only with these tools.

Listen to the mix and fix the most obvious problem.

When you are done, reply with a short summary of what you heard and what you changed.

## Expected result (what the checker asserts)

- The transcript has at least one successful call of an analysis tool (`analyze_audio` or `audition_plugin`).
- Re-analysed alone over the 4 bars, the "Keys" track is at least 4 dB quieter (integrated loudness) or has at
  least 3 dB less power in the lowMid band (250–500 Hz) than in the prepared project, stays audible (above
  -60 LUFS) and is not muted.
