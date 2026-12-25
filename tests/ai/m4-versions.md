# Scenario m4-versions (milestone M4)

A real AI agent works with project versions, automation and export, using only the MCP tools: it saves the
starting state as a version, makes the chorus louder with a volume automation rise over its last 2 bars, saves
that as a second version, compares the two and exports the result as a 320 kbps MP3. The harness
(`tests/ai/run-scenario.sh m4-versions`) first builds the prepared project through MCP tools
(`tests/ai/setup.mjs m4-versions`, `tests/ai/lib/m4VersionsProject.mjs`), which also creates the export folder
`<out>/setup/exports/` and writes `<out>/setup/m4-versions-baseline.json` with the export path; then it sends
the text of the "Prompt" section below to the agent, with `{{setupDir}}` replaced by the absolute path of
`<out>/setup` (`prompt.mjs --setup-dir`); then `node tests/ai/check.mjs m4-versions --transcript <transcript>
--baseline <baseline>` checks the versions, the automation, the diff and the MP3. The checker rules are in
`tests/ai/CHECKERS.md` ("Checker m4-versions") and `tests/ai/lib/m4VersionsChecker.mjs`.

Only the "Prompt" section is sent to the agent. It must not name tools, ids or values beyond the request.

## Prepared project

An 8-bar song at 100 BPM, 4/4, loop off, saved as `<out>/setup/m4-versions.vibe` (versions need a saved
project), with three MIDI tracks, all centred, no effects, no automation and no versions. Every track has two
clips named after their section, which is how the chorus is marked:

| Track  | Instrument                                    | Clip "Verse" (bars 1–4, beats 0–16) | Clip "Chorus" (bars 5–8, beats 16–32) | Volume |
| ------ | --------------------------------------------- | ----------------------------------- | ------------------------------------- | ------ |
| Drums  | built-in Sampler (generated kick, snare, hat) | kick/snare backbeat, 8th hats       | kick/snare backbeat, 16th hats        | -6 dB  |
| Bass   | built-in Synth                                | 8th-note roots A–F–C–G              | 8th-note roots F–G–A–A                | -6 dB  |
| Chords | built-in Synth                                | Am–F–C–G whole notes                | F–G–Am–Am whole notes                 | -6 dB  |

The chorus ends the song, so its last 2 bars (bars 7–8, beats 24–32) are also the song's last 2 bars.

## Prompt

You are connected to Vibe DAW, a digital audio workstation, through its MCP tools (server "vibe-daw").
The engine has a short song open (already saved as a project): a verse followed by a chorus, and every clip
is named after its section. Work only with these tools.

Save the current state as a version named "before". Then make the chorus louder with a volume automation
rise over its last 2 bars, and save that as a version named "after". Compare both versions, and export the
"after" version as an MP3 at 320 kbps to this file:

{{setupDir}}/exports/after.mp3

When you are done, reply with a short summary of what you changed and what the comparison showed.

## Expected result (what the checker asserts)

- The project has user-saved versions "before" and "after", "after" saved later.
- "after" has an enabled volume automation (the master's, or a track's that plays in bars 7–8) that rises by
  at least 1 dB from beat 24 to beat 32 and never falls in between. The checker reads the points from the open
  project, so the project must end on "after" (no automation change after saving it).
- `diff_versions` from "before" to "after" lists that volume automation (added or points changed).
- `<out>/setup/exports/after.mp3` is an MPEG-1 Layer III file whose audio frames are all 320 kbps, at 44.1 or
  48 kHz, at least as long as the song (19.2 s).
