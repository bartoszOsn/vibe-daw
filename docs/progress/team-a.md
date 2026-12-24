# Team A

Edited only by the orchestrator of team A. "Now": at most 15 lines, always current. Log: newest first, one line per task.

## Now
- In progress: T-132 (verified; conflicts with T-127 to resolve. Commit 466b25a says feat(T-132) by mistake: it holds only a progress note, the code is not on develop yet), T-193 (review round 2), T-194 (review approved; verification), T-201 + T-202 (small UI fixes; T-202 reported by the PM)
- Hotfix of the burst for the MVP: PR 10 to `main` from `claude/project-thread-zqzib1`, for the PM to merge; macOS jobs often get no runner
- Next: T-195 (cause fixed in T-193; needs Windows repeats), T-198, T-197, T-196, T-120, T-133, T-137, T-136
- Until 2026-12-24 06:00 UTC the two C++ test jobs of CI skipped about a quarter of the tests (random list order); fixed in 4a4aca6
- Nightly CI did not start on 2026-12-24. A manual run was green on all three systems (51495724447). Check the next night

## Log
- 2026-12-24 — T-132 done: warped audio clips follow the project tempo (Rubber Band, stretched copies in the background).
- 2026-12-24 — T-124 done: track.duplicate, mixer.adjust (relative change of several tracks), track.setColor, track.setArmed for several tracks. Also fixes MCP tests failing at random while the bundle is rebuilt.
- 2026-12-24 — T-123 done: groups in every track feature (move, delete, sends, meters, analysis, export, automation, diff). Also fixes loud bursts from audio memory that was not read yet (Tracktion patches).
- 2026-12-24 — T-190 done: play, stop and record buttons of MIDI keyboards (MCU, HUI, MMC, MIDI real-time). Hardware checks for the PM are listed in its report.
- 2026-12-23 — T-119 done: clip looping (`clip.setLoop`), second local Tracktion patch for exact loop lengths.
- 2026-12-23 — T-189 done: play/pause button, Stop returns to the start of playback, then to the song start.
- 2026-12-23 — T-122 done: track groups in the engine (`track.group`, `track.ungroup`), nested groups allowed.
