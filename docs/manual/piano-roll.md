# Piano roll

The piano roll shows the notes of one MIDI clip. Double-click a clip to open it, or select it and press **Enter**.

![The piano roll](images/piano-roll.png)

Pitch goes up, time goes to the right. The stronger a note's colour, the harder it is played. The bars at the bottom show
the same **velocity**.

## Add and delete notes

- **Double-click** an empty place to add a note. Double-click a note to delete it.
- **Draw mode** is faster for many notes. Press **B** or click **Draw**. Then click to add a note, or drag to set its length
  at the same time. Press **B** again to leave draw mode.

A new note gets the length that you drew or resized last.

## Edit notes

| To do this | Do that |
|---|---|
| Select | Click a note, or drag a box around several. **Ctrl+A** selects all |
| Move | Drag, or use the arrow keys. **Shift+↑** and **Shift+↓** move by an octave |
| Change the length | Drag the left or right edge |
| Copy by dragging | Hold **Ctrl** while you drag |
| Copy, cut, paste | **Ctrl+C**, **Ctrl+X**, **Ctrl+V** |
| Duplicate | **Ctrl+D** |
| Delete | **Delete** |
| Change the velocity | Drag a bar in the strip at the bottom |

**Ctrl+V** pastes where you last clicked an empty place, or at the playhead if you moved that afterwards. You can paste
several times in a row, and you can paste into another clip.

## Grid and quantize

**Grid** sets the note value that everything snaps to, from 1/1 to 1/32, also as triplets. **Adaptive** follows the zoom.
Hold **Alt** to ignore the grid.

**Quantize** (**Ctrl+U**) moves the selected notes to the nearest grid line. If nothing is selected, it moves all notes.
This is useful after playing something in on a keyboard.

## Hear the notes

The key next to the mouse pointer lights up and shows its name. Press a key on the piano to hear it with the track's
instrument.

With the **headphones** button on, you also hear notes while you draw them or move them up and down.

## Zoom

Use **Ctrl + mouse wheel** for time and **Alt + mouse wheel** for pitch, or the **H** and **V** buttons.

## Clips that loop

For a [looped clip](clips.md#looped-clips), the piano roll shows only the part that repeats. The number next to the loop sign
says how often it plays. A change is heard in every repeat.

![The piano roll of a one-bar drum loop](images/piano-roll-loop.png)

If the clip has notes outside the loop, a button shows how many. Click it to see them. **Quantize** does not work on looped
clips yet.
