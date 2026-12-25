# Scenario m1-loop (milestone M1)

A real AI agent builds a short loop in Vibe DAW using only the MCP tools. The harness
(`tests/ai/run-scenario.sh m1-loop`) sends the text of the "Prompt" section below to the agent, then
`node tests/ai/check.mjs m1-loop` checks the project in the engine. The checker rules are in
`tests/ai/CHECKERS.md` ("Checker m1-loop") and `tests/ai/lib/m1LoopChecker.mjs`.

Only the "Prompt" section is sent to the agent. Keep it a natural user request: it must not name tools,
pitches or other implementation hints, because the scenario tests whether the agent figures them out.

## Prompt

You are connected to Vibe DAW, a digital audio workstation, through its MCP tools (server "vibe-daw").
The engine has a new, empty project open. Work only with these tools.

Create a 4-bar loop at 100 BPM: a MIDI track with a synth playing a C–Am–F–G chord progression, one chord
per bar, and a bass line on a second track.

When you are done, reply with a short summary of the tracks, clips and notes you created.

## Expected result (what the checker asserts)

- Tempo 100 BPM.
- At least 2 MIDI tracks with an instrument; every MIDI track that plays notes has an instrument.
- One track plays C, Am, F, G in bars 1–4, one chord per bar (pitch classes, any voicing).
- Another track plays a bass line with notes in every bar 1–4, all below C4 (MIDI 60), i.e. octave ≤ 3.
