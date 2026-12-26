# Team A

Edited only by the orchestrator of team A. "Now": at most 15 lines, always current. Log: newest first, one line per task.

## Now
- In progress: T-120 (review of the last fix, then verification), T-212 (fixes after review), T-157 (review)
- Next: T-228, T-121, T-134, T-138, T-196, T-217, T-222, T-223, T-229
- Nightly CI: macOS does not compile until team B's T-215 is merged; T-226 (team B) has the three failing macOS tests

## Log
- 2026-12-26 — T-233 done: the end of an audio recording could freeze the app for good on Windows (nested shared lock in Tracktion).
- 2026-12-26 — T-230 done: the automation undo crash was fixed by T-216; a race test through the real commands guards it.
- 2026-12-26 — T-157 done: own context menus everywhere, browser menu, shortcuts and DevTools off.
- 2026-12-26 — T-212 done: commands of a batch can refer to results of earlier ones.
- 2026-12-26 — T-120 done: looped clips can be split anywhere; a note cut by the split ends there, as in Ableton Live.
- 2026-12-26 — T-213 done: analyses, renders and exports run beside playback, reads and edits; Stop acts at once while recording.
- 2026-12-25: T-133 done (clip pitch, source tempo detection with beat times and drift)
- 2026-12-25 — T-136 done: sidechains in the engine, joined with the instrument layers.
- 2026-12-25 — T-221 done: staging app (optimised, DevTools in the Help menu, engine errors in the console) and a production build without them.
- 2026-12-25 — T-206 done: renders and exports start complete when a plugin has latency.
- 2026-12-25 — T-216 done: removing automation points during playback no longer crashes the audio thread.
- 2026-12-25 — T-219 done: looped clips show every repeat, marks and a loop sign on the tracks (PM's report).
- 2026-12-25 — T-211 done: automated values of hosted plugins never overwrite the values that were set (red Windows test T-124).
- 2026-12-25 — T-198 done: a seek right after the loop is switched off is not lost; the stopped play head stays.
- 2026-12-25 — T-201 done: a track moved by keyboard keeps the focus.
- 2026-12-25 — T-207 done: Stop, reads and meters go on during a large batch; one graph build per batch.
- 2026-12-25 — T-137 done: design and prototype of instrument layers (racks, drum pads, separate VST3 outputs) as tracks inside the track.
- 2026-12-25 — T-194 done: after a take the playhead stands at its end; three timing tests no longer depend on machine speed.
- 2026-12-24 — T-197 done: undo and redo are exact when several gestures overlap.
- 2026-12-24 — T-193 done: playback starts complete (no lost first note, click or clip start, no doubled block), and rebuilding the graph while playing costs no audio block.
- 2026-12-24 — T-202 done: no gap above the add-track buttons in an empty project (reported by the PM).
- 2026-12-24 — T-132 done: warped audio clips follow the project tempo (Rubber Band, stretched copies in the background).
- 2026-12-24 — T-124 done: track.duplicate, mixer.adjust (relative change of several tracks), track.setColor, track.setArmed for several tracks. Also fixes MCP tests failing at random while the bundle is rebuilt.
- 2026-12-24 — T-123 done: groups in every track feature (move, delete, sends, meters, analysis, export, automation, diff). Also fixes loud bursts from audio memory that was not read yet (Tracktion patches).
- 2026-12-24 — T-190 done: play, stop and record buttons of MIDI keyboards (MCU, HUI, MMC, MIDI real-time). Hardware checks for the PM are listed in its report.
- 2026-12-23 — T-119 done: clip looping (`clip.setLoop`), second local Tracktion patch for exact loop lengths.
- 2026-12-23 — T-189 done: play/pause button, Stop returns to the start of playback, then to the song start.
- 2026-12-23 — T-122 done: track groups in the engine (`track.group`, `track.ungroup`), nested groups allowed.
