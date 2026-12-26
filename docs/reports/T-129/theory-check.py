#!/usr/bin/env python3
"""T-129 AC2: a table of scales written by hand from music theory, compared with tests/fixtures/theory-table.json
(which the C++ and UI tests hold the engine's and the UI's theory modules to)."""
import json
import sys
from pathlib import Path

PC = {"C": 0, "D": 2, "E": 4, "F": 5, "G": 7, "A": 9, "B": 11}


def pc(name):
    return (PC[name[0]] + name.count("#") - name[1:].count("b")) % 12


# key: (notes, triads, sevenths)
TABLE = {
    "C major": ("C D E F G A B", "C Dm Em F G Am Bdim", "Cmaj7 Dm7 Em7 Fmaj7 G7 Am7 Bm7b5"),
    "A minor": ("A B C D E F G", "Am Bdim C Dm Em F G", "Am7 Bm7b5 Cmaj7 Dm7 Em7 Fmaj7 G7"),
    "F# harmonic minor": ("F# G# A B C# D E#", "F#m G#dim Aaug Bm C# D E#dim",
                          "F#m(maj7) G#m7b5 Amaj7#5 Bm7 C#7 Dmaj7 E#dim7"),
    "G# harmonic minor": ("G# A# B C# D# E F##", "G#m A#dim Baug C#m D# E F##dim",
                          "G#m(maj7) A#m7b5 Bmaj7#5 C#m7 D#7 Emaj7 F##dim7"),
    "A melodic minor": ("A B C D E F# G#", "Am Bm Caug D E F#dim G#dim",
                        "Am(maj7) Bm7 Cmaj7#5 D7 E7 F#m7b5 G#m7b5"),
    "D dorian": ("D E F G A B C", "Dm Em F G Am Bdim C", "Dm7 Em7 Fmaj7 G7 Am7 Bm7b5 Cmaj7"),
    "E phrygian": ("E F G A B C D", "Em F G Am Bdim C Dm", "Em7 Fmaj7 G7 Am7 Bm7b5 Cmaj7 Dm7"),
    "Bb lydian": ("Bb C D E F G A", "Bb C Dm Edim F Gm Am", "Bbmaj7 C7 Dm7 Em7b5 Fmaj7 Gm7 Am7"),
    "G mixolydian": ("G A B C D E F", "G Am Bdim C Dm Em F", "G7 Am7 Bm7b5 Cmaj7 Dm7 Em7 Fmaj7"),
    "B locrian": ("B C D E F G A", "Bdim C Dm Em F G Am", "Bm7b5 Cmaj7 Dm7 Em7 Fmaj7 G7 Am7"),
    "Eb major": ("Eb F G Ab Bb C D", "Eb Fm Gm Ab Bb Cm Ddim", "Ebmaj7 Fm7 Gm7 Abmaj7 Bb7 Cm7 Dm7b5"),
    # Five and six note scales: the chords of the parent scale that use only their own notes.
    "C major pentatonic": ("C D E G A", "C Am", "Am7"),
    "A minor pentatonic": ("A C D E G", "Am C", "Am7"),
    "E blues": ("E G A Bb B D", "Em G", "Em7"),
    "C chromatic": ("C Db D Eb E F F# G Ab A Bb B", "", ""),
}
INTERVALS = {"": [0, 4, 7], "m": [0, 3, 7], "dim": [0, 3, 6], "aug": [0, 4, 8], "maj7": [0, 4, 7, 11],
             "7": [0, 4, 7, 10], "m7": [0, 3, 7, 10], "m7b5": [0, 3, 6, 10], "dim7": [0, 3, 6, 9],
             "m(maj7)": [0, 3, 7, 11], "maj7#5": [0, 4, 8, 11]}


def chord(symbol):
    cut = 1
    while cut < len(symbol) and (symbol[cut] == "#" or symbol[cut] == "b"):
        cut += 1
    root = pc(symbol[:cut])
    return [symbol, [(root + i) % 12 for i in INTERVALS[symbol[cut:]]]]


root = Path(__file__).resolve().parents[3]
keys = {k["name"]: k for k in json.loads((root / "tests/fixtures/theory-table.json").read_text())["keys"]}
failures = []
for name, (notes, triads, sevenths) in TABLE.items():
    expected = {"notes": notes.split(), "pitchClasses": [pc(n) for n in notes.split()],
                "triads": [chord(c) for c in triads.split()], "sevenths": [chord(c) for c in sevenths.split()]}
    if name not in keys:
        failures.append(f"{name}: not in the table")
        continue
    for field, value in expected.items():
        if keys[name][field] != value:
            failures.append(f"{name} {field}: expected {value}, table has {keys[name][field]}")
scales = {k["scale"] for k in keys.values()}
print(f"{len(TABLE)} keys checked; table has {len(keys)} keys over {len(scales)} scales")
print("\n".join(failures) or "OK")
sys.exit(1 if failures else 0)
