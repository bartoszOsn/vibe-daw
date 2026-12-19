# Golden renders

Reference audio files for golden render tests (T-013). Helper: `tests/support/GoldenCompare.h`.

## How a golden test works

```cpp
const auto result = vibe::test::compareWithGolden (renderedFile, "my-feature-1bar.wav",
                                                   vibe::test::GoldenTolerance{});
if (result.updated)
    WARN (result.message);
INFO (result.message);
CHECK (result.passed);
```

The rendered file is compared with `tests/goldens/<name>` sample by sample. Both limits of
`GoldenTolerance` must hold:

- `maxAbsSampleDiff` (default `1e-4`, about -80 dBFS): largest allowed `|rendered - golden|` of any sample.
- `maxRmsDiffDb` (default `-85` dBFS): largest allowed RMS of the difference signal. Not -90:
  one 16-bit LSB is 3.05e-5 = -90.3 dBFS, so -90 would leave only ~0.3 dB of headroom and a
  widespread 1-2 LSB rounding drift between compilers (MSVC/clang/gcc, FMA) would fail although
  the per-sample limit (~3 LSB) allows it. -85 dBFS still catches anything audible. Before relying
  on the defaults for a new synth golden, check it on all three CI platforms.

Different sample rate, channel count or length always fails. Any NaN or infinite sample in either
file always fails (the message names the file, channel and sample index); in update mode such a
render is never recorded. The golden name must be a plain file name (no `/`, `\`, `:` or `..`). On failure the message shows the
largest difference, its channel and sample index, the RMS difference in dBFS and both file formats.

## Recording or updating goldens

Goldens are **never** created or changed implicitly. A missing golden fails with a message.
To record new goldens or accept an intended change, run the tests with `VIBE_UPDATE_GOLDENS=1`:

```sh
VIBE_UPDATE_GOLDENS=1 ctest --preset linux-debug -R "<test name regex>" --output-on-failure
```

In this mode a missing or differing golden is overwritten with a byte copy of the render and the
test passes with a warning (`created` / `overwrote ... golden`). A golden that already matches
within tolerance is left untouched. Only the exact value `1` enables updating.

Afterwards: run the tests again **without** the variable, listen to / inspect the new file, and
commit it together with an explanation (in the commit body and the task report) of why the audio
changed.

## Keep goldens small

Git stores every version of these binary files. Render as little as the test needs: short ranges
(tens of milliseconds to a bar), mono where possible, 16-bit PCM unless the test needs float
(levels above 0 dBFS or very quiet details). Name files after their content, e.g.
`empty-edit-50ms-stereo-16bit.wav`.

## Files

| File | Test | Content |
|---|---|---|
| `sine-440hz-mono-16bit.wav` | `T-013 golden: synthetic 440 Hz sine, mono 16-bit` | 960 samples of a 440 Hz sine at -6 dBFS, 48 kHz |
| `empty-edit-50ms-stereo-16bit.wav` | `T-013 golden: offline render of an empty edit is silence` | 50 ms offline render of an empty edit, 48 kHz stereo |
| `synth-c4-1bar-mono-16bit.wav` | `T-017 AC1 rendering C4 for 1 bar through the default synth matches the golden file` | Built-in synth (`device.addInstrument` defaults), C4 velocity 100 for one 4/4 bar at 120 BPM, plus 0.25 s release tail; 2.25 s, 48 kHz, block size 512, left channel of the stereo master (both channels are identical, checked by the test) |
| `synth-empty-clip-1bar-mono-16bit.wav` | `T-017 AC2 rendering an empty MIDI clip through the synth produces silence (golden)` | Same project with an empty 1-bar clip: 2.25 s of digital silence, 48 kHz mono |
