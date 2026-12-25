# Checkers of the real-AI scenarios

**These are the answers.** An agent that runs a scenario must not read this file. How to run a scenario and
`check.mjs` is in `README.md`.

## Checker m1-loop

Implemented in `lib/m1LoopChecker.mjs` (keep this section in sync).

- **Sounding notes**: unmuted notes of unmuted MIDI clips, cut at the clip end (notes beyond it do not play),
  at song position `clip.start + note.start`. A note sounds in bar _b_ if it overlaps that bar by more than
  1e-6 beats (a note ending exactly on a bar line does not leak into the next bar). Bar length comes from
  the time signature. Only bars 1–4 are looked at; anything after them is ignored.
- **R1 tempo**: `|tempoBpm − 100| < 0.01`.
- **R2 tracks**: at least 2 MIDI tracks have an instrument (≥ 1 device), and every MIDI track that plays notes
  in bars 1–4 has one (notes on a track without an instrument are silent).
- **R3 chords** (one track with an instrument): bar 1 = C {C E G}, bar 2 = Am {A C E}, bar 3 = F {F A C},
  bar 4 = G {G B D}. For each bar the set of sounding pitch classes must
  1. contain all three pitch classes of the triad (any octave, inversion, doubling or arpeggio),
  2. contain only notes of the C major scale (the whole progression is diatonic to C major, so a chromatic
     note means a wrong chord, e.g. A major instead of A minor), and
  3. contain at most **one** pitch class outside the triad (a 7th, 9th or passing tone is fine; two chords at
     once or a scale run is not).
- **R4 bass** (another track with an instrument): at least one note sounding in each of bars 1–4, and every
  note it plays in bars 1–4 has MIDI pitch **< 60**, i.e. octave ≤ 3 (MIDI 60 = C4, ADR-046). Bass notes
  are not required to be chord roots.
- R3 and R4 must be met by two **different** tracks (every pair is tried, so track names and order do not
  matter). Loop settings, clip names, velocities and rhythms are not checked.

Tests (no AI needed): `mcp-server/test/aiM1Checker.test.ts` (rules on the hand-made correct
`mcp-server/test/fixtures/ai-m1-loop-pass.json` and wrong variants: tempo 120, wrong chord, chord order, chromatic note, two
chords per bar, bass too high, bass missing a bar, single track, missing instrument) and
`mcp-server/test/aiHarness.integration.test.ts` (engine.sh, the bridge, check.mjs against a real engine, and
`run-scenario.sh` end-to-end with `mcp-server/test/fixtures/fake-claude.mjs` in place of `claude`, which also
checks the isolation flags and that its working directory is outside the repo). Both run with
`pnpm --filter @vibe-daw/mcp-server test`.

## Checker m2-mix

Implemented in `lib/m2MixChecker.mjs` (keep this section in sync). The prepared project
(`lib/m2MixProject.mjs`, built by `setup.mjs m2-mix`): 96 BPM, 4-bar loop, MIDI tracks Drums (Sampler with
generated kick/snare/hat, 0 dB), Bass (Synth, -3 dB) and Chords (Synth, 0 dB), all centred, no effects, no
sends, no return tracks, saved as `<out>/setup/m2-mix.vibe`.

- **Chord track**: the one MIDI track named `Chords` (case-insensitive, trimmed). If there is none (renamed,
  deleted) or more than one, every rule fails.
- **R1 volume**: `volumeDb` below the initial 0 dB by more than 0.01 dB, above -inf (-100 dB), and the track
  not muted (muting or silencing is not "sitting behind").
- **R2 pan**: `-0.5 ≤ pan ≤ -0.05` (slightly left).
- **R3 reverb return**: a track of kind `return` (not muted, volume above -inf) has a built-in `reverb` device
  that is not bypassed, and the chord track has a send to that same return with `levelDb > -100` (-inf).
  Pre- or post-fader, other devices on the return and other returns are fine.
- **R4 EQ**: the chord track has a built-in `eq` device that is not bypassed whose low shelf cuts:
  `lowShelfGain ≤ -1 dB` with `lowShelfFreq ≤ 500 Hz` (parameter values from `list_parameters_device`). The
  built-in EQ has no separate low-cut filter, so its low shelf is the band that reduces the low end; a cut
  only on the mid or high bands, or a `filter` device, does not count.

Tests (no AI needed): `mcp-server/test/aiM2Checker.test.ts` (rules on the recorded unchanged prepared project
`mcp-server/test/fixtures/ai-m2-mix-initial.json`, which must fail every rule, and on the recorded edited
project `ai-m2-mix-pass.json` with one defect at a time) and `mcp-server/test/aiM2Scenario.integration.test.ts`
(`setup.mjs` against a real engine, `check.mjs` failing on the prepared project and passing after the edits were
applied through the bridge, and `run-scenario.sh m2-mix` end-to-end with the fake `claude`). The two fixtures
were recorded with `node tests/ai/check.mjs m2-mix --save <file>` after `setup.mjs m2-mix` and after the scripted
edits; re-record them the same way if the project format changes.

## Checker m3-listen

Implemented in `lib/m3ListenChecker.mjs` (keep this section in sync). The prepared project
(`lib/m3ListenProject.mjs`, built by `setup.mjs m3-listen`): 96 BPM, 4-bar loop, MIDI tracks Drums (Sampler,
-12 dB), Bass (Synth, -12 dB), Keys (Synth with low-mid chords, -10 dB, then a built-in EQ with +9 dB at 300 Hz,
Q 1) and Lead (Synth, -14 dB), all centred, no returns, saved as `<out>/setup/m3-listen.vibe`. Measured alone,
Keys is about 10 dB louder than the loudest other track (-19.5 vs -29.5 LUFS, Linux Debug) with most of its
energy in lowMid; the full mix does not clip (-2.4 dBTP) and its analysis description names a muddy lowMid
bump. The setup then measures every track (below) and writes `<out>/setup/m3-listen-baseline.json`.

- **Measurement** (`measureTracks`): `analyze_audio` with `target: "tracks"`, one track at a time, beats 0–16, no
  spectrogram, through the read-only connection: integrated loudness, true peak and the power (`powerDb`) of
  each band. A track's render includes its clips, devices and fader but not mute/solo, sends or the master.
- **Offending track**: the one non-return track named `Keys` (case-insensitive, trimmed); none or several fails R2.
- **R1 listened**: the transcript (`--transcript`) has at least one successful `analyze_audio` or
  `audition_plugin` call (ADR-088). A call counts when its result is not an error (stream-json: a `tool_result`
  without `is_error`; bridge log: `isError: false`). Other tools (meters, render) do not count. Without
  `--transcript` R1 fails.
- **R2 fixed**: compared with the baseline, Keys is at least **4 dB** quieter (integrated LUFS) **or** has at
  least **3 dB** less `lowMid` (250–500 Hz) power; it must stay audible (above -60 LUFS) and not be muted.
  How it is done is free (fader, synth level, EQ cut, removing the boost, a compressor...); lowering other
  tracks or the master does not count. Without `--baseline` R2 fails.

Tests (no AI needed): `mcp-server/test/aiM3Checker.test.ts` (rules on the recorded unchanged prepared project
`mcp-server/test/fixtures/ai-m3-listen-initial.json`, which must fail, and on `ai-m3-listen-pass.json`, the
project fixed through a command (Keys fader -6 dB); variants without an analysis call, failed analysis calls,
boundaries, muted, silenced, renamed; the transcript parser for both formats) and
`mcp-server/test/aiM3Scenario.integration.test.ts` (`setup.mjs` and the baseline against a real engine, the bridge
call log, `check.mjs` failing on the prepared project and passing after an EQ fix or a fader fix through the
bridge, failing when the transcript has no analysis call, and `run-scenario.sh m3-listen` end-to-end with the
fake `claude`: listen and fix / listen only / fix blind). The fixtures were recorded with
`node tests/ai/check.mjs m3-listen --transcript <bridge log> --baseline <baseline> --save <file>` after
`setup.mjs m3-listen` plus a bridge `get_project` and `analyze_audio`, and again after
`set_volume_mixer` Keys -16 dB; re-record them the same way if the project format or the synth changes.

## Checker m4-versions

Implemented in `lib/m4VersionsChecker.mjs` (keep this section in sync). The prepared project
(`lib/m4VersionsProject.mjs`, built by `setup.mjs m4-versions`): 100 BPM, 4/4, loop off, 8 bars; MIDI tracks
Drums (Sampler), Bass (Synth) and Chords (Synth), all -6 dB, each with a clip "Verse" (beats 0–16) and a clip
"Chorus" (beats 16–32); no automation, no versions; saved as `<out>/setup/m4-versions.vibe`. The setup also
creates `<out>/setup/exports/` and writes `<out>/setup/m4-versions-baseline.json` with `exportPath`
(`<out>/setup/exports/after.mp3`, the path the prompt asks for). The chorus ends the song, so "its last 2 bars"
are beats 24–32 either way.

Engine reads (`collectM4Versions`, read-only): `list_versions`; `diff_versions` from "before" to "after" and from
"after" to `current`; `get_automation` of every volume lane of the open project (tracks and master); the MP3 at
the baseline's `exportPath` (`lib/mp3Header.mjs`: ID3v2 skipped, every MPEG frame header walked).

- **Versions**: user-saved versions (not automatic ones) named `before` / `after`, case-insensitive and
  trimmed, the last saved one if several.
- **R1 versions**: both exist and "after" has the higher id (was saved later).
- **R2 rise**: "after" has an enabled volume automation that rises by **≥ 1 dB** from beat 24 to beat 32 and
  never falls in between (0.01 dB tolerance; values just after beat 24 and just before beat 32, points in
  between; linear interpolation, curves ignored). The lane is the master's volume or the volume of a
  non-return, unmuted track with an unmuted clip in beats 24–32. The points of "after" are read from the open
  project, so `diff_versions after -> current` must list **no automation change**: the agent has to end on
  "after" (it has to export that state anyway). Other differences (e.g. a fader move) are ignored.
- **R3 diff**: `diff_versions before -> after` lists an `automationAdded`, or an `automationChanged` with
  property `points`, of target `volume`, on a lane that passes R2 (if none passes, any such change). The detail
  also reports whether the agent compared itself (successful `diff_versions` / `toggle_ab_version` calls in the
  transcript); that is informational, not required.
- **R4 MP3**: the file at `exportPath` exists, its first frame (after an ID3v2 tag) is MPEG-1 Layer III, every
  audio frame (the LAME Info frame excluded) is **320 kbps**, 44.1 or 48 kHz, the frames reach the end of the
  file (an ID3v1 tag is allowed) and the audio is at least as long as the song (19.2 s) minus 0.1 s.

Tests (no AI needed): `mcp-server/test/aiM4Checker.test.ts` (rules on the recorded prepared project
`mcp-server/test/fixtures/ai-m4-versions-initial.json`, which must fail every rule, and on the recorded
`ai-m4-versions-pass.json` with one defect at a time: no "after" (AC2), no "before", wrong order, automatic
versions, falling/flat/too small/dipping/early rises, disabled lane, muted/return track, master lane, automation
changed after "after", diff without the change, 192 kbps, VBR, MPEG-2, too short, not an MP3; the MP3 parser on
synthesized frames; the prompt) and `mcp-server/test/aiM4Scenario.integration.test.ts` (`setup.mjs` against a
real engine; `check.mjs` failing on the prepared project and without "after", passing after the steps through
the bridge, failing for a 192 kbps export, for automation changed after saving "after" and while switched to
"before"; `run-scenario.sh m4-versions` end-to-end with the fake `claude`: all steps / no "after"). The fixtures
were recorded with `node tests/ai/check.mjs m4-versions --baseline <baseline> [--transcript <bridge log>]
--save <file>` after `setup.mjs m4-versions` and after the scripted steps; re-record them the same way if the
project format changes.
