// T-037: checker of the real-AI scenario "m1-loop" (tests/ai/m1-loop.md).
//
// Pure function over the engine state, no I/O: `checkM1Loop({ project, notes })` where `project` is the
// result of `get_project` (project.get) and `notes` maps every MIDI clip id to its `list_notes` notes.
// Unit-tested in mcp-server/test/aiM1Checker.test.ts; used by tests/ai/check.mjs against a live engine.
//
// Rules (documented in tests/ai/CHECKERS.md, keep both in sync):
//  R1 tempo: |tempoBpm - 100| < 0.01.
//  R2 tracks: at least 2 MIDI tracks have an instrument (a device) and every MIDI track that plays notes in
//     bars 1-4 has one (notes on a track without an instrument are silent).
//  R3 chords: some MIDI track with an instrument (the "chord track") plays, in each of bars 1-4, the triad
//     C, Am, F, G (in that order, one per bar). "Plays in bar b" = the set of pitch classes of the notes
//     sounding in bar b, where it must
//       a) contain all three pitch classes of the triad (any octave, any voicing, arpeggios allowed),
//       b) contain only pitch classes of the C major scale (C D E F G A B: the whole progression is
//          diatonic to C major, so a chromatic note means a wrong chord), and
//       c) contain at most 1 pitch class outside the triad (allows a 7th, a 9th or a passing tone, rejects
//          "all chords at once" or a scale run).
//  R4 bass: a different MIDI track with an instrument (the "bass track") has at least one note sounding in
//     each of bars 1-4, and every note it plays in bars 1-4 has pitch < 60, i.e. octave <= 3 (MIDI 60 = C4,
//     ADR-046).
//  R3 and R4 must hold for two distinct tracks; every (chord, bass) pair of tracks is tried.
//
// "Sounding" (shared by R2-R4): notes of unmuted MIDI clips, unmuted notes only, cut to the clip window
// (notes beyond the clip end are not played, schema Note/Clip), placed at clip.start + note.start; a note
// sounds in bar b when it overlaps [b * beatsPerBar, (b + 1) * beatsPerBar) by more than 1e-6 beats, so a
// note that ends exactly on a bar line does not leak into the next bar. beatsPerBar comes from the time
// signature (numerator * 4 / denominator). Anything after bar 4 is ignored.

export const M1_TEMPO_BPM = 100;
export const M1_BARS = 4;
/** Bass notes must be below C4 (MIDI 60 = C4, ADR-046): octave <= 3. */
export const M1_BASS_PITCH_LIMIT = 60;

/** C, Am, F, G as pitch classes (0 = C). */
export const M1_PROGRESSION = [
  { name: "C", pitchClasses: [0, 4, 7] },
  { name: "Am", pitchClasses: [9, 0, 4] },
  { name: "F", pitchClasses: [5, 9, 0] },
  { name: "G", pitchClasses: [7, 11, 2] },
];

/** C major scale pitch classes. */
export const C_MAJOR_SCALE = [0, 2, 4, 5, 7, 9, 11];

const EPSILON = 1e-6;
const TEMPO_TOLERANCE = 0.01;
const MAX_EXTRA_PITCH_CLASSES = 1;
const PITCH_CLASS_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

function pitchClassNames(pitchClasses) {
  return `{${[...pitchClasses]
    .sort((a, b) => a - b)
    .map((pc) => PITCH_CLASS_NAMES[pc])
    .join(" ")}}`;
}

/** Note name with octave, MIDI 60 = C4. */
export function noteName(pitch) {
  return `${PITCH_CLASS_NAMES[pitch % 12]}${Math.floor(pitch / 12) - 1}`;
}

function beatsPerBar(project) {
  const signature = project.timeSignature;
  if (!signature || !(signature.numerator > 0) || !(signature.denominator > 0)) return 4;
  return (signature.numerator * 4) / signature.denominator;
}

/** Notes of one track that actually play, in song beats: [{ pitch, start, end }]. */
function soundingNotes(track, notesByClip) {
  const result = [];
  for (const clip of track.clips ?? []) {
    if (clip.kind !== "midi" || clip.muted === true) continue;
    for (const note of notesByClip[clip.id] ?? []) {
      if (note.muted === true) continue;
      const end = Math.min(note.start + note.length, clip.length);
      if (end - note.start <= EPSILON) continue; // starts at/after the clip end: not played
      result.push({
        pitch: note.pitch,
        start: clip.start + note.start,
        end: clip.start + end,
      });
    }
  }
  return result;
}

/** notes[] per bar 0..M1_BARS-1 (a note may appear in several bars). */
function notesPerBar(notes, barBeats) {
  const bars = Array.from({ length: M1_BARS }, () => []);
  for (const note of notes) {
    for (let bar = 0; bar < M1_BARS; ++bar) {
      const overlap = Math.min(note.end, (bar + 1) * barBeats) - Math.max(note.start, bar * barBeats);
      if (overlap > EPSILON) bars[bar].push(note);
    }
  }
  return bars;
}

function trackLabel(track) {
  return `"${track.name}" (${track.id})`;
}

/** Problems of `track` as the chord track (empty = it plays C, Am, F, G). */
function chordProblems(bars) {
  const problems = [];
  M1_PROGRESSION.forEach((chord, bar) => {
    const present = new Set(bars[bar].map((note) => note.pitch % 12));
    const missing = chord.pitchClasses.filter((pc) => !present.has(pc));
    const outOfScale = [...present].filter((pc) => !C_MAJOR_SCALE.includes(pc));
    const extra = [...present].filter((pc) => !chord.pitchClasses.includes(pc));
    const label = `bar ${bar + 1} (${chord.name} ${pitchClassNames(chord.pitchClasses)}) has ${pitchClassNames(present)}`;
    if (missing.length > 0) problems.push(`${label}: missing ${pitchClassNames(missing)}`);
    else if (outOfScale.length > 0) problems.push(`${label}: ${pitchClassNames(outOfScale)} not in C major`);
    else if (extra.length > MAX_EXTRA_PITCH_CLASSES)
      problems.push(`${label}: ${extra.length} pitch classes outside the triad (max ${MAX_EXTRA_PITCH_CLASSES})`);
  });
  return problems;
}

/** Problems of `track` as the bass track (empty = a bass line below C4 in every bar). */
function bassProblems(bars) {
  const problems = [];
  bars.forEach((notes, bar) => {
    if (notes.length === 0) problems.push(`bar ${bar + 1}: no notes`);
    const high = notes.filter((note) => note.pitch >= M1_BASS_PITCH_LIMIT);
    if (high.length > 0)
      problems.push(
        `bar ${bar + 1}: notes at or above C4 (${[...new Set(high.map((note) => noteName(note.pitch)))].join(", ")})`,
      );
  });
  return problems;
}

/**
 * Checks the m1-loop scenario result.
 * @param {{ project: object, notes: Record<string, object[]> }} state
 * @returns {{ ok: boolean, checks: { name: string, ok: boolean, detail: string }[] }}
 */
export function checkM1Loop(state) {
  const { project } = state;
  const notesByClip = state.notes ?? {};
  const checks = [];
  const add = (name, ok, detail) => checks.push({ name, ok, detail });

  // R1
  const tempo = project.tempoBpm;
  add(
    "tempo is 100 BPM",
    typeof tempo === "number" && Math.abs(tempo - M1_TEMPO_BPM) < TEMPO_TOLERANCE,
    `tempoBpm = ${tempo}`,
  );

  // R2
  const barBeats = beatsPerBar(project);
  const midiTracks = (project.tracks ?? []).filter((track) => track.kind === "midi");
  // "Has an instrument" = at least one device. Correct while only built-in instruments exist (M1); once effect
  // devices land, check that the track's first device is an instrument (pluginId / device role) instead,
  // otherwise a MIDI track with only an effect would pass (review T-037 #8).
  const withInstrument = midiTracks.filter((track) => (track.devices ?? []).length > 0);
  const analysed = midiTracks.map((track) => ({
    track,
    hasInstrument: (track.devices ?? []).length > 0,
    bars: notesPerBar(soundingNotes(track, notesByClip), barBeats),
  }));
  const silentWithNotes = analysed.filter((t) => !t.hasInstrument && t.bars.some((notes) => notes.length > 0));
  add(
    ">= 2 MIDI tracks with an instrument",
    withInstrument.length >= 2,
    `${midiTracks.length} MIDI track(s), ${withInstrument.length} with an instrument: ` +
      (midiTracks.map((track) => `${trackLabel(track)} devices=${(track.devices ?? []).length}`).join(", ") || "none"),
  );
  add(
    "every MIDI track that plays notes has an instrument",
    silentWithNotes.length === 0,
    silentWithNotes.length === 0
      ? "ok"
      : `no instrument on ${silentWithNotes.map((t) => trackLabel(t.track)).join(", ")}`,
  );

  // R3 + R4
  const candidates = analysed.filter((t) => t.hasInstrument);
  const chordReports = candidates.map((t) => ({
    t,
    problems: chordProblems(t.bars),
  }));
  const bassReports = candidates.map((t) => ({
    t,
    problems: bassProblems(t.bars),
  }));
  const chordTracks = chordReports.filter((r) => r.problems.length === 0);
  const bassTracks = bassReports.filter((r) => r.problems.length === 0);
  let pair;
  for (const chord of chordTracks)
    for (const bass of bassTracks) if (!pair && chord.t.track.id !== bass.t.track.id) pair = { chord, bass };

  const describe = (reports) =>
    reports.length === 0
      ? "no MIDI track with an instrument"
      : reports
          .map((r) => `${trackLabel(r.t.track)}: ${r.problems.length === 0 ? "ok" : r.problems.join("; ")}`)
          .join(" | ");
  add(
    "a track plays C, Am, F, G (one chord per bar, bars 1-4)",
    chordTracks.length > 0,
    chordTracks.length > 0
      ? `chord track ${chordTracks.map((r) => trackLabel(r.t.track)).join(", ")}`
      : describe(chordReports),
  );
  add(
    "a track plays a bass line below C4 (octave <= 3) in bars 1-4",
    bassTracks.length > 0,
    bassTracks.length > 0
      ? `bass track ${bassTracks.map((r) => trackLabel(r.t.track)).join(", ")}`
      : describe(bassReports),
  );
  add(
    "chords and bass are on two different tracks",
    pair !== undefined,
    pair
      ? `chords ${trackLabel(pair.chord.t.track)}, bass ${trackLabel(pair.bass.t.track)}`
      : chordTracks.length > 0 && bassTracks.length > 0
        ? "the only chord and bass candidates are the same track"
        : "missing chord or bass track",
  );

  return { ok: checks.every((check) => check.ok), checks };
}
