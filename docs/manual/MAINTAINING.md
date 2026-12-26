# Maintaining the user manual

For the agents that keep the manual up to date. Users do not need this page.

Covers `develop` up to: `59be5f0` (2026-12-26)

## Rules

- **Reader:** a musician who may have used another DAW, and knows nothing about this repository. No task numbers, command
  names, ADRs or code.
- **Language:** plain English. Names of buttons, menus and presets exactly as in the UI, in bold. Shortcuts as on Windows.
- **Only what works.** Describe what is merged to `develop` and was seen in the running app. No plans, no "coming soon".
- **Engine first, UI later.** Many functions reach the engine (and so the AI agent) before they have buttons. They are listed in
  `ai-agent.md`, "What only the agent can do today", with a short note on the page of the topic. When the UI arrives, describe it
  on that page and remove both the note and the row.
- One topic, one place; other pages link to it.
- Bugs and unclear behaviour found on the way go to the orchestrators or the PM, not into the manual.

## Update

1. See what changed since the commit above: `git log --oneline <commit>..origin/develop`, and the tasks with status
   `Zrobione` in Notion (`docs/BACKLOG.md`). Skip what users cannot notice (tests, refactoring, CI).
2. For each remaining task read its report `docs/reports/T-NNN.md` and the changed UI code (`git diff <commit>..origin/develop
   -- ui/src schema/commands`). Check the pages it touches, and also `shortcuts.md`, `ai-agent.md` and `troubleshooting.md`.
3. Try it in the app, change the text, and take new pictures of what looks different.
4. Run `python3 scripts/check_manual.py` (links, headings, pictures).
5. Write the new commit and date above, also if nothing else had to change.

A useful check for "agent only": the commands in `schema/commands/` that no file in `ui/src` calls.

## Pictures

Pictures are made by a script, so they can be renewed at any time:

```sh
cmake --preset linux-debug && cmake --build --preset linux-debug --target vibe-engine
pnpm install --frozen-lockfile
pnpm --filter ui manual:screenshots                 # all pictures
pnpm --filter ui manual:screenshots -g "mixer"      # one topic
```

The script is `ui/manual/screenshots.spec.ts`, its song is `ui/manual/demoSong.ts`. It uses the port 7653, so close other
engines first. Look at every new picture. Commit only pictures that show something new (`git checkout` the others): meters
and spectra differ a little in every run.
