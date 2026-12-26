# Team B

Edited only by the orchestrator of team B. "Now": at most 15 lines, always current. Log: newest first, one line per task.

## Now
- Phase 2, areas of team B (docs/decisions/phase-2-plan.md): device parameters and panels, synths, sampler, piano roll, samples, ears.
- Working on: T-166 and T-149 (review findings), T-130 (development). T-149 AC2 needs the resampler of T-121.
- Next step: T-171, T-168, T-176, T-174, T-175, T-155, T-205; then T-131, T-151, T-152 and the follow-ups (Notion).
- Lesson: merge develop into open branches as soon as the other team merges, and integrate at once when CI is green; branches conflict within hours. Never run Playwright twice at the same time in one worktree (shared engine record): reviewer and tester take turns.

## Log
- 2026-12-26 — T-129 done: project key with changes along the song, and one scale and chord theory for engine and UI, checked by a shared table.
- 2026-12-26 — T-150 done: analysis.masking: pairs of tracks that hide each other, with band, bars, strength and the cut that helps; the same function for the EQ panel.
- 2026-12-26 — T-156 done: notes.split and notes.humanize (1/f timing, accents, four characters, repeatable by seed) with a preview that is heard and never saved.
- 2026-12-26 — T-215 done: causes of three Windows timing failures fixed (message queue, settings journal, sample library locks), a T-213 test corrected; the engine compiles on macOS again.
- 2026-12-26 — T-169 done: drum synth panel: eight pads that play and light up, waveform and parameters per drum, kit menu; live data reports drum hits; a typed value is never lost nor written into another project.
- 2026-12-26 — T-209 done: agent analyses, renders and exports wait in a queue instead of timing out; progress while waiting; edits never reach the wrong project.
- 2026-12-25 — T-167 done: synth panel: oscillator waves, filter curve with envelope amount, two envelopes with draggable points.
- 2026-12-25 — T-220 done: the piano roll of a looped clip shows only the loop, with a loop sign, the number of repeats and a play head (reported by the PM).
- 2026-12-25 — T-210 done: project.get reports the audio folder; the headless engine keeps the last recovery copy when the terminal closes.
- 2026-12-25 — T-208 done: shorter MCP results (a volume change 1.2 KB instead of 6.8 KB), filters for get_project and list_tracks, tool names in batch_edit.
- 2026-12-25 — T-165 done: delay, reverb and chorus panels drawn from the engine's formulas; no stale values after an interrupted drag; frequency picker and key races fixed.
- 2026-12-25 — T-173 done: grid list with triplets, copy, cut, paste, duplicate and Ctrl+drag of notes; notes.add accepts muted.
- 2026-12-25 — T-192 done: the MCP tool list shrank from 870 KB to 168 KB; describe_tool gives details; a size budget test.
- 2026-12-25 — T-164 done: filter and compressor panels with exact curves, level dot and scrolling gain reduction.
- 2026-12-25 — T-162 done: every frequency control has a small piano keyboard to pick a note; only Hz is stored.
- 2026-12-25 — T-191 done: the MCP server waits for a clean engine shutdown, which lost recovery copies before; no races in the test tooling.
- 2026-12-24 — T-172 done: notes are added and deleted by double click, drawn to length, resized at both edges; Alt switches snapping off.
- 2026-12-24 — T-145 done: six drum kits and a drum pattern with a per-drum description for their audition.
- 2026-12-24 — T-163 done: framework for graphical device panels; EQ panel with draggable bands, exact curve and live spectrum.
- 2026-12-24 — T-146 done: the delay can follow the project tempo with note values from 1/1 to 1/32, dotted and triplet.
- 2026-12-24 — T-147 done: single sampler sounds can be added, changed and removed without cutting others; kits from files; choke groups.
- 2026-12-24 — T-161 done: parameter controls by type (dropdowns, switches, typed values) in devices, mixer and track headers.
- 2026-12-24 — T-170 done: the piano roll keyboard lights up, plays and previews notes; one module per tool.
- 2026-12-24 — T-200 done: the worst-case sample search is over 10 times faster; it had turned CI red.
- 2026-12-24 — T-127 done: live spectra and gain reduction for device panels (`live.watch`), `live.getData` for agents.
- 2026-12-24 — T-199 done: the T-104 loop-end tests no longer depend on machine speed; Windows repeats include them.
- 2026-12-24 — T-144 done: drum synth with eight drums; no hanging notes after bypass or mute in all built-in instruments.
- 2026-12-24 — T-148 done: sample folders, background index and search; engine settings written by one thread with a journal.
- 2026-12-24 — T-128 done: editable synth with 22 parameters and 8 presets, old sound unchanged at the defaults.
- 2026-12-24 — T-125 done: live notes (`track.noteOn`, `noteOff`, `playNote`); one CMake function for all Tracktion patches.
- 2026-12-23 — T-126 done: parameter types, choices, plain defaults, text values in `device.setParameter`.
