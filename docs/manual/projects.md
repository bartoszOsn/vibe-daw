# Projects

A project is one song: its tracks, clips, sounds, mix and versions.

## Save and open

| Action | Shortcut |
|---|---|
| New project | **Ctrl+N** |
| Open… | **Ctrl+O** |
| Save | **Ctrl+S** |
| Save As… | **Ctrl+Shift+S** |

A project is a **folder** whose name ends in `.vibe`, for example `Night Drive.vibe`. Every audio file that you import or
record is copied into it. To back up a song or move it to another computer, copy the whole folder. The original samples are
not needed any more, but VST3 plugins must be installed on the other computer too.

A dot in front of the name in the window title means that there are unsaved changes. When you open another project or start
a new one, Vibe DAW asks whether to save them first.

## Undo and redo

**Ctrl+Z** takes back the last change, and **Ctrl+Shift+Z** or **Ctrl+Y** brings it back. One gesture is one step, however
long it takes: a whole fader movement is undone at once. The **Edit** menu names the step that would be undone.

An AI agent's changes are in the same history, so you can undo them in the same way.

These things are not in the undo history: playing and moving the playhead, arming a track, and the preferences.
Opening a project or switching to another [version](versions.md) clears the history.

## After a crash

While you have unsaved changes, Vibe DAW makes a safety copy every two minutes, and also after every 25 changes. It never
touches your saved project by doing this. If the app stops before you saved, it offers the copy at the next start:

![The question whether to recover unsaved work](images/recovery.png)

- **Restore** opens the copy. Save it afterwards.
- **Discard** deletes the copy.
- **Later** asks again at the next start.

A recording that was cut off by a crash is recovered as well, as far as its file can be read.
