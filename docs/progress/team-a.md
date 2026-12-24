# Team A

Edited only by the orchestrator of team A. "Now": at most 15 lines, always current. Log: newest first, one line per task.

## Now
- In progress: T-123 (also fixes loud bursts from unread audio memory; review 4), T-132 (review 3)
- Hotfix of the burst for the MVP: branch `claude/project-thread-zqzib1` from `main`, PR for the PM to merge
- Next: T-193, T-120, T-124, T-137, T-136
- Nightly CI did not start on 2026-12-24 (no scheduled run listed). A manual run with repeats was green on all three systems, incl. the first full macOS run (51495724447). Check the next night

## Log
- 2026-12-24 — T-190 done: play, stop and record buttons of MIDI keyboards (MCU, HUI, MMC, MIDI real-time). Hardware checks for the PM are listed in its report.
- 2026-12-23 — T-119 done: clip looping (`clip.setLoop`), second local Tracktion patch for exact loop lengths.
- 2026-12-23 — T-189 done: play/pause button, Stop returns to the start of playback, then to the song start.
- 2026-12-23 — T-122 done: track groups in the engine (`track.group`, `track.ungroup`), nested groups allowed.
