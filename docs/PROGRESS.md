# Progress

The orchestrator keeps this file current. A new session reads "Current state" first.
Keep "Current state" short (≤ 25 lines); move history to the session log.

## Current state
<!-- current-state:start -->
- Updated: 2026-12-21
- Phase: M0 done (16/16). M4 started (T-077, T-079, T-083, T-080, T-078, T-081, T-086, T-082, T-069, T-092, T-070, T-072, T-103, T-104, T-105, T-071, T-084, T-073, T-102, T-074, T-085, T-075, T-076, T-087, T-109, T-106, T-110, T-107, T-088, T-108, T-112, T-113, T-114, T-116, T-117 done). M4 COMPLETE (T-111, T-115 post-MVP). M3 COMPLETE (T-059…T-068). M2 started (T-038, T-047, T-050, T-039, T-040, T-055, T-049, T-096, T-041, T-048, T-097, T-056, T-042, T-046, T-045, T-052, T-053, T-057, T-099, T-044, T-100, T-054, T-098, T-058, T-043, T-051 done). M1 done (T-090, T-016, T-017, T-019, T-020, T-089, T-024, T-021, T-026, T-022, T-027, T-023, T-093, T-091, T-029, T-032, T-030, T-028, T-031, T-033, T-094, T-025, T-036, T-095, T-034, T-037, T-035 done). M1 COMPLETE.
- In progress: none (M4 handoff to PM)
- Blocked: none
- Waiting for PM: see "Questions for PM"
- Next step: continue M2 (PM gets the M1 build + feature checklist; no waiting, PM decision 2026-12-19).
- Build: `scripts/setup.sh`, `export CPM_SOURCE_CACHE=$HOME/.cache/CPM`, `cmake --preset linux-debug && cmake --build --preset linux-debug`.
<!-- current-state:end -->

## Questions for PM
Open questions that need Bartek's decision. Orchestrator asks them in Polish; record the answer and date here.

| # | Date | Question | Affects | Answer |
|---|---|---|---|---|
| Q1 | 2026-12-18 | Potwierdź wymagania niefunkcjonalne w PRD §8 (wydajność, autozapis, odporność na awarię wtyczki). | ADR-008 | 2026-12-19: potwierdzone w całości (ADR-034) |
| Q2 | 2026-12-18 | Repozytorium jest prywatne, więc minuty GitHub Actions są limitowane (darmowo 2000 min/mies.; macOS liczy się x10, Windows x2). Pełny build JUCE+Tracktion na macOS przy każdym pushu na develop zużyje limit po kilku zadaniach. Propozycja: Linux + Windows przy każdym pushu na develop, macOS tylko przy PR do main i ręcznie; T-003 AC2 sprawdzane ręcznym uruchomieniem na wszystkich 3 systemach. Alternatywy: repo publiczne (darmowe minuty bez limitu) albo macOS przy każdym pushu (płatne minuty). | T-003 | 2026-12-18: macOS tylko przy PR do main i ręcznie (ADR-014) |
| Q3 | 2026-12-18 | Izolacja awarii wtyczek (VST3 w osobnym procesie) to istotna zmiana architektury. Propozycja: w MVP tylko autozapis + skanowanie wtyczek w osobnym procesie, pełna izolacja po MVP. Zgoda? | ADR-021, PRD §8 | 2026-12-19: zgoda (ADR-034) |
| Q4 | 2026-12-18 | Czy zwykły użytkownik ma mieć w UI panel analizy („uszy”: głośność, widmo, opis)? Obecnie zaplanowane tylko dla agenta (MCP). | M3 | 2026-12-19: tylko jeśli tanie w implementacji (ADR-034) |
| Q5 | 2026-12-18 | Tymczasowe progi wydajności (T-051, build release): render offline ≥ 4× czasu rzeczywistego, 0 przerw w 30 s przy 16 ścieżkach. Czy to odpowiada „przeciętnemu laptopowi”? | T-051 | 2026-12-19: tak, progi zostają (ADR-034) |
| Q6 | 2026-12-18 | T-010 AC3 wymaga zalogowanej sesji Claude Code, a kontener agentów nie jest zalogowany. Wszystko inne działa (testy MCP, `claude mcp add` + `claude mcp list` = Connected). Propozycja: Bartek uruchamia instrukcję z `mcp-server/README.md` ręcznie na Windows (lub zmieniamy AC3 na: `claude mcp list` pokazuje Connected + test klienta MCP). | T-010 | 2026-12-18: zmienić AC3 na test automatyczny |
| Q7 | 2026-12-19 | T-012 AC3: ręczne sprawdzenie aplikacji desktop na Windows (okno otwiera się, UI łączy się z silnikiem). Do pobrania jako artefakt CI (dodawany w osobnej poprawce). Nie blokuje `done`. | T-012 | 2026-12-19: działa, ale okno otwiera się większe niż monitor (ucięty pasek tytułu) → T-093 |
| Q8 | 2026-12-19 | T-093 AC3: pobierz nowy artefakt CI `VibeDAW-windows-debug` (develop) i sprawdź, czy okno otwiera się w całości widoczne (z paskiem tytułu). Nie blokuje `done`. | T-093 | |
| Q9 | 2026-12-19 | T-091 AC3: w aplikacji desktop na Windows z prawdziwym wyjściem audio naciśnij Spację przy klipie z syntezatorem i potwierdź, że słychać dźwięk. Możliwe po scaleniu paska transportu (T-032) i nagłówków ścieżek; klip można też utworzyć przez MCP. Nie blokuje `done`. | T-091 | |
| Q10 | 2026-12-20 | T-035 AC3: w aplikacji na Windows sprawdź, że Plik → Otwórz, Zapisz jako i Importuj audio otwierają systemowe okna wyboru pliku, a przeciągnięcie pliku WAV (także kilku naraz) z Eksploratora na ścieżkę audio go importuje. Nie blokuje `done`. | T-035 | |
| Q11 | 2026-12-20 | PM requested (2026-12-20) a "Connect AI" dialog in MVP with instructions for Claude, ChatGPT and MCP JSON (PRD §5 keeps the full wizard and ChatGPT support post-MVP; ChatGPT chat only accepts remote MCP servers). How to cover ChatGPT: via OpenAI Codex (local MCP, recommended), via a remote HTTP MCP + tunnel, or leave it out? PRD change proposal: move a simple instructions dialog into MVP. | T-099 || 2026-12-20: via OpenAI Codex (local MCP, works with a ChatGPT subscription); simple dialog moves into MVP, full wizard stays post-MVP |
| Q12 | 2026-12-20 | T-052: w aplikacji na Windows sprawdź, że przeciągnięcie instrumentu/efektu z lewego panelu przeglądarki na ścieżkę lub łańcuch urządzeń go dodaje (nie da się tego przetestować na Linuksie). Nie blokuje `done`. | T-052 | |
| Q13 | 2026-12-20 | T-044 AC3: w aplikacji na Windows otwórz okno edytora wtyczki VST3 (przez agenta: `device.openEditor`), poruszaj gałką, sprawdź że Ctrl+Z ją cofa, a okno zamyka się po usunięciu urządzenia, nowym projekcie i wyjściu z aplikacji. Przycisk w UI przyjdzie z T-054. Nie blokuje `done`. | T-044 | |
| Q14 | 2026-12-21 | (Nie pilne, przed pierwszym publicznym wydaniem.) Eksport MP3 używa biblioteki LAME na licencji LGPL. Przy publicznym wydaniu licencja wymaga udostępnienia jej kodu źródłowego. Dziś wskazujemy oficjalne archiwum na SourceForge (z sumą SHA-256). Czy przy wydaniach mamy też dołączać to archiwum obok instalatora? | T-092, docs/THIRD_PARTY.md | open (asked at release time) |

## Blocked tasks
| Task | Date | Reason | Attempts | What would unblock it |
|---|---|---|---|---|

## Session log
Newest first. One entry per session: date, tasks finished, tasks blocked, notable decisions.

- 2026-12-20 — T-063 done: `analysis.analyze` (levels, bands, optional spectrogram PNG of master or tracks over a beat range) (ADR-081). T-098 attempt 1 failed on Windows CI (missing include), fix merged.
- 2026-12-20 — T-098 merged (in_progress until Windows CI runs AC1): Windows null device without REALTIME process priority; Tracktion reader threads stopped before engine teardown (ADR-042 update).
- 2026-12-20 — T-054 done: device parameter sliders with engine display text, preset menu and Edit button in the device chain (ADR-080).
- 2026-12-20 — T-062 done (Linux CI log confirms the headless spectrogram tests, run 50653707478). Note: Windows test `T-016 track.create during playback does not stop the transport` failed once in that run (transport restarts 1) and passed on rerun; flaky, watch it (T-098 removes REALTIME process priority in tests, which may help).
- 2026-12-20 — T-062 merged (in_progress until the Linux CI log shows the headless spectrogram test, ADR-017): STFT spectrogram PNG with log-frequency axis, magma map, bitmap-font labels (ADR-079).
- 2026-12-20 — T-059 done: analysis render of a track, a set of tracks or the master on a copy of the Edit, leaving project state and undo untouched (ADR-078).
- 2026-12-20 — T-044 and T-100 done: Windows CI green after the PM made the repository public (Actions were blocked by billing 11:28–16:20 UTC); run https://github.com/bartoszOsn/vibe-daw/actions/runs/50646441696.
- 2026-12-20 — T-100 merged (in_progress until Windows CI confirms AC2/AC3, ADR-017; Actions blocked by billing since ~11:30 UTC, PM asked): self-contained MCP server bundle shipped with the desktop app (ADR-077).
- 2026-12-20 — T-061 done: spectral band analysis (average spectrum, 7 bands, centroid, rolloff) as a pure offline function (ADR-076).
- 2026-12-20 — T-044 merged (in_progress until the Windows CI plugin-editor smoke run is green, ADR-017): `device.openEditor/closeEditor`, editor windows in the desktop app, GUI gestures as undoable `device.setParameter` (ADR-075). Note: develop commit b55bc60 is mislabelled `feat(T-044)` but only holds docs; the T-044 code is in the following commit.
- 2026-12-20 — T-099 done: "Connect AI" dialog (Claude Desktop, Claude Code, ChatGPT via Codex, JSON) built from new read-only `app.getMcpInfo` (ADR-074).
- 2026-12-20 — T-057 done: Vitest MCP scenario building a small mix (synth, sampler, EQ, compressor, VST3 preset, reverb return with sends, master) with project and render fixtures (A-T057). Note: develop commit f7a1eac is mislabelled `test(T-057)` but only marks T-099 in progress; the T-057 code is in the following commit.
- 2026-12-20 — T-053 done: device chain view (left-to-right devices, bypass, delete, drag/Alt+Arrow reorder, folding) (ADR-073).
- 2026-12-20 — T-052 done: browser sidebar (Instruments, Audio Effects, Plugins, search, rescan, double-click and drag-and-drop onto tracks/device chain) (ADR-072).
- 2026-12-20 — T-045 done: built-in Sampler as Vibe's own lock-free plugin (32 voices, 10 ms release), `sampler.setSounds`; drum-kit golden re-recorded (ADR-071).
- 2026-12-20 — T-046 done: built-in effects (Tracktion EQ subclass, own compressor/delay/chorus/filter, juce::Reverb wrapper) with parameter smoothing; goldens per effect (ADR-070).
- 2026-12-20 — T-042 done: plugin presets (ADR-069). PM asked how many tasks remain to MVP: 42 open of 98 (M2 12, M3 9, M4 21).
- 2026-12-20 — T-056 done: mixer view with returns, sends and master (ADR-068).
- 2026-12-20 — T-097 done: 3 green Windows CI runs (50598906161, 50602804182, 50606184974) with no juce_Thread assertion.
- 2026-12-20 — T-048 done: return tracks and sends (ADR-067). PM confirmed the T-037 AI-check approach (both: Claude agent via bridge + optional local run).
- 2026-12-20 — T-041 done: device parameters (ADR-066).
- 2026-12-20 — T-096 done (attempt 2; Windows CI run 50598906161 green incl. smoke tests).
- 2026-12-20 — T-097 merged (review APPROVE; root cause: JUCE thumbnail cache thread 2 s stop timeout on loaded Windows runners), stays in_progress until 3 green Windows CI runs (AC2). Follow-up T-098 added.
- 2026-12-20 — T-049 done: master channel, new projects at 0 dB master, goldens +3.000 dB (ADR-065).
- 2026-12-20 — T-055 done: mixer controls and meters in the track headers (ADR-064).
- 2026-12-20 — T-040 done: device chain commands; plugin state persisted at save time without undo (ADR-063).
- 2026-12-20 — T-096 attempt 1 failed on Windows CI (run 50583836954): MSVC compiled UTF-8 test literals in the ANSI code page. Fix: `/utf-8` for MSVC on our targets.
- 2026-12-20 — T-096 merged (verification PASS on Linux), stays in_progress until Windows CI shows the smoke tests still pass with the title wait (ADR-017, ADR-062).
- 2026-12-20 — T-060 done: loudness and level statistics, own BS.1770-4 / Tech 3342 implementation (ADR-061).
- 2026-12-20 — T-039 done (Windows CI run 50581587416 green).
- 2026-12-20 — T-039 merged (verification PASS on Linux; Windows-only code awaits CI before `done`): plugin scanning in child processes (ADR-060).
- 2026-12-20 — T-050 done: level metering, `mixer.getMeters` + `mixer.meters` (ADR-059).
- 2026-12-20 — T-035 done (Windows CI bridge smoke test passed, run 50571890202): native file bridge (ADR-058). M1 complete.
- 2026-12-20 — T-035 merged (review APPROVE), stays in_progress until Windows CI evidence for AC2 (ADR-017).
- 2026-12-20 — T-047 done: mixer volume/pan/mute/solo commands (ADR-057).
- 2026-12-20 — T-037 done: real-AI scenario harness; AC1 run by a Claude agent via the MCP bridge (ADR-056). Backlog: master 0 dB default added to T-049, new T-096 (non-ASCII shell events on Linux); ADR-057 recorded for T-047.
- 2026-12-20 — T-034 done (attempt 2; attempt 1 failed on the T-036 fixture lacking `dirty`): undo/redo and file operations in the UI (ADR-055).
- 2026-12-20 — T-095 done: transport and track header interaction polish (ADR-053).
- 2026-12-20 — T-038 done: test VST3 plugins (ADR-054), Windows CI run 50562420009. M2 started (PM: continue without waiting).
- 2026-12-20 — T-036 done: scripted MCP scenario builds and renders a song through MCP tools only (fixture via VIBE_UPDATE_GOLDENS=1).
- 2026-12-20 — T-094 done: fades stay in beats across tempo changes (ADR-051).
- 2026-12-20 — T-025 done: UI-to-MCP parity check (ADR-052), CI run 50558495963.
- 2026-12-19 — T-033 done: audio clips in the UI, waveforms, import, fade/gain handles (ADR-050).
- 2026-12-19 — T-031 done (attempt 2; attempt 1 failed on a stale e2e test after T-028): piano roll editing (ADR-049). ci fix: stopped position from frozen play head (ADR-048).
- 2026-12-19 — T-028 done: clip editing gestures, edit.batch, clip.setStart (ADR-047). Note: `T-016 transport RPC integration (AC1)` failed once under parallel ctest load on Linux (passed on rerun); investigating.
- 2026-12-19 — T-030 done: piano roll view (ADR-046). PM asked to stop after M1 for manual testing before M2.
- 2026-12-19 — T-032 done: transport bar, loop strip, playhead (ADR-045); follow-up T-095.
- 2026-12-19 — T-029 done: track headers with add/rename/delete/reorder (ADR-044).
- 2026-12-19 — T-093 and T-091 done with Windows CI evidence (run 50509573456); PM checks listed as Q8/Q9.
- 2026-12-19 — T-023 done: clip.getPeaks waveform query with peak cache (ADR-043).
- 2026-12-19 — T-027 done: arrangement view with ruler, lanes, clips and zoom (ADR-041). Windows engine-shutdown assertion fixed (ADR-042).
- 2026-12-19 — T-022 done: audio clip gain/fades/offset, proxy-free audio playback (ADR-040); follow-up T-094. Windows CI fixes for T-019/T-016 merged.
- 2026-12-19 — T-026 done: Ableton-like dark layout with resizable panels and design tokens (ADR-038).
- 2026-12-19 — T-091 merged (system audio output, ADR-039), waiting for Windows CI evidence.
- 2026-12-19 — T-086 unblocked (PM answered Q1/Q3).
- 2026-12-19 — T-021 done: audio file import with a content-addressed store (ADR-037).
- 2026-12-19 — T-024 done: engine-enforced read/full access per connection, MCP --read-only (ADR-036).
- 2026-12-19 — T-089 done: project.render offline render command (ADR-035).
- 2026-12-19 — T-020 done: clip.duplicate, clip.split, clip.update (ADR-033).
- 2026-12-19 — T-019 done: notes.update, notes.quantize, notes.transpose (ADR-032).
- 2026-12-19 — RPC fix: IXWebSocket non-blocking server sends, fixes Windows connection stall (ADR-031).
- 2026-12-19 — T-016 done: transport commands with real-time headless playback (ADR-030).
- 2026-12-19 — T-007 test fix: stalled-client RPC tests faster (Windows CI timeouts).
- 2026-12-19 — T-018 done: per-process test temp isolation; verified on CI (run 50427550102).
- 2026-12-19 — T-012 done: desktop app with WebView (ADR-028); Windows build + smoke test, macOS build on CI. AC3 manual check → Q7.
- 2026-12-19 — T-017 done: device.addInstrument with a deterministic built-in synth (ADR-029).
- 2026-12-19 — CI fixes: Windows-portable app UI test, null-device test waits for Tracktion MIDI rescan.
- 2026-12-19 — T-090 done: real-time null audio device for headless playback (ADR-027).
- 2026-12-19 — CI fix on develop: MSVC-portable json comparisons in tests, robust stdin-EOF check script.
- 2026-12-18 — T-015 done: MIDI clip and note commands (ADR-026).
- 2026-12-18 — T-010 done: MCP server with tools generated from the schema (ADR-025); AC3 per PM decision Q6 (ADR-023).
- 2026-12-18 — T-011 done: browser UI skeleton with Playwright e2e against a headless engine (ADR-024).
- 2026-12-18 — T-014 done: backlog for M1–M4 planned (T-019..T-092, ADR-021); T-086 autosave needs PM (Q1); new PM questions Q3–Q5.
- 2026-12-18 — T-009 done: track commands; tester caught a stray undo step from Tracktion deferred sort, fixed generally in the dispatcher (ADR-022).
- 2026-12-18 — T-008 done: project.save/open with `<name>.vibe/` folders (ADR-020).
- 2026-12-18 — T-003 done: CI green on develop push (Linux, Windows) and manual run (Linux, Windows, macOS).
- 2026-12-18 — T-007 done: WebSocket JSON-RPC server with project.changed (ADR-018). T-003 merged, verification pending (ADR-017). New task T-018 (ADR-019). ~2 h pause from a usage limit.
- 2026-12-18 — T-013 done: golden WAV comparison helper (ADR-016).
- 2026-12-18 — T-005 done: command dispatcher, project.new/get, edit.undo/redo (ADR-015).
- 2026-12-18 — T-004 done: command schema + Python codegen to C++/TS (ADR-013).
- 2026-12-18 — T-006 done: EngineHost, `vibe-engine --headless`, offline WAV render (ADR-012).
- 2026-12-18 — T-002 done: Catch2 v3.9.1 harness, headless tracktion::Engine smoke test (ADR-011).
- 2026-12-18 — T-001 done: CMake skeleton, JUCE 8.0.6 + Tracktion Engine 3.2.0 pinned via CPM, vibe-engine --version (ADR-009, ADR-010).
- 2026-12-18 — Repository set up: docs, agents, skills, hooks, backlog M0 + M1 seeds. No product code yet.
- 2026-12-20 20:15 UTC: T-064 done (plain-English analysis description, ADR-082; review APPROVE after 1 fix round, tester PASS 459/459). T-043 workflow merged with empty pins; first dispatch (run 50673775417) failed safely: release tag release_xt_1.3.4 not found in surge-synthesizer/surge (404), no binary downloaded. T-098 fix f0e417b merged; its CI run was cancelled by the next push, checked in run 50673767839.
- 2026-12-20 20:30 UTC: T-098 done: AC1 PASS on Windows CI (run 50673767839, attempt 3 succeeded after the BELOW_NORMAL runner fix). Develop CI green on Linux and Windows.
- 2026-12-20 21:00 UTC: T-058 done (real-AI scenario m2-mix, A-T058; review APPROVE, tester PASS via bridge, 460/460 ctest, 130 mcp tests). T-043 second dispatch (run 50674720626) listed the releases-xt 1.3.4 assets; GitHub digest null, so hashes pinned TOFU (ADR-083). T-051 merged (review APPROVE, minors: per-track peak and resync assertions); benchmark.yml and oss-plugin.yml dispatched on develop.
- 2026-12-20 21:20 UTC: T-043 done (Surge XT 1.3.4 scanned and played on Linux and Windows, run 50679669205; ADR-083) and T-051 done (benchmark run 50679671196: 19.9x real time, 0 overruns; A-T051).
- 2026-12-20 22:25 UTC: PM feedback (Windows build): drag controls (track volume, clip gain, fades, ...) change the sound only on mouse release. Confirmed by design in current code (one command per gesture on release). Added T-101 (live values during drag, one undo step per gesture), prioritised next.
- 2026-12-20 22:40 UTC: T-065 done (analysis.audition, ADR-084; review APPROVE, tester PASS 468/468 + mutation check). T-077 review CHANGES_REQUESTED (master volume automation overwrote the stored volume; played values leaked into project.get for sends/built-ins); fixed in 9499d9f, re-review next. ADR-085 records the automation lock exception.
- 2026-12-21 00:10 UTC: T-077 done (automation commands, ADR-086; 1 fix round, re-review APPROVE, tester PASS 483/483 + 157 e2e, mutation check). M4 started. T-101 review APPROVE (minors); its branch must be rebased onto T-077 (same setters; live writes must respect automation explicit values).
- 2026-12-21 UTC: T-101 done (live values while dragging, one undo step per gesture, ADR-087; rebased onto T-077, re-review APPROVE, tester PASS 494/494 + 161 e2e). Answers PM feedback 2026-12-20.
- 2026-12-21 UTC: T-066 done (MCP image content, tools analyze_audio/audition_plugin, analyze cap 300 s, ADR-088; review APPROVE, tester PASS 484/484 + 145 mcp tests).
- 2026-12-21 UTC: T-067 done (M3 MCP scenario, A-T067; review APPROVE, tester PASS, 148 mcp tests, ~2.5 s per analysis call). T-079 review CHANGES_REQUESTED (stale head.json could hide unversioned work); fixed with a SHA-256 of the project file in head.json, re-review next.
- 2026-12-21 UTC: T-079 done (project versions, ADR-089; 1 fix round for stale head.json, re-review APPROVE, tester PASS 506/506 + 2 mutation checks).
- 2026-12-21 UTC: T-068 done (real-AI scenario m3-listen, A-T068; review APPROVE, tester PASS via bridge: agent analysed, found Keys, cut the EQ). M3 COMPLETE.
- 2026-12-21 UTC: T-083 done (WAV export, ADR-090; review APPROVE + minor fixes for NaN/inf and temp location, tester PASS 517/517 + mutation check).
- 2026-12-21 UTC: T-080 done (A/B comparison, ADR-091; review APPROVE + fix round for seamless position, tester PASS 523/523 + 2 mutation checks). ADR-092 pre-recorded for T-078 (in review).
- 2026-12-21 UTC: T-078 done (automation lanes UI, ADR-092; review APPROVE + minor fixes, tester PASS 170 e2e + 523 ctest). Added T-102 (live audible breakpoint drags). T-086 review CHANGES_REQUESTED (restore could replace unsaved work or land on a newer saved file); fixed, re-review next.
- 2026-12-21 UTC: T-081 done (version diff, ADR-093; review APPROVE, tester PASS 529/529 + mutation check). T-086 round-2 fixes APPROVED; one rare data-loss window (old copy deleted before the new copy is written) being fixed before verification.
- 2026-12-21 UTC: T-086 done (autosave + crash recovery, ADR-094; 3 review rounds, tester PASS 553/553 incl. SIGKILL AC1, e2e 173, mutation check on write order).
- 2026-12-21 UTC: T-082 done (Versions panel + transport A/B button, ADR-096; review APPROVE with 6 minors fixed, tester PASS: e2e 180, repeat-each 5, mutation checks). Develop CI: fixed macOS build (no floating charconv) and UI prettier; macOS tests then showed 58 VST3-hosting aborts accumulated since 2026-12-19 -> new task T-103.
- 2026-12-21 UTC: T-069 done (test audio/MIDI input devices, ADR-097; review APPROVE + minors fixed; tester FAIL on a flaky MIDI timestamp test (attempt 1), root cause fixed, re-verification PASS 565/565, 100 repeats under load).
- 2026-12-21 UTC: T-092 done (LAME 3.100 shared library, ADR-095; Windows/macOS evidence from CI run 50800714341).
- 2026-12-21 UTC: T-103 merged (macOS CI restored, ADR-098; review APPROVE; green run 50837775934 on the same tree); stays in progress until a develop CI run confirms AC1/AC2 (ADR-017).
- 2026-12-21 UTC: T-070 done (device settings commands, ADR-099; review APPROVE + minors fixed; tester PASS 578/578 + mutations). Develop CI 272aba4: Windows flake in T-080 AC1 (toggle load time held the playhead) -> new task T-104.
- 2026-12-21 UTC: T-072 done (metronome + count-in, ADR-100; review APPROVE + minors fixed; tester PASS 586/586 + mutations). T-104 review: CHANGES_REQUESTED (loop-end snap in performPlay), fixing.
- 2026-12-21 UTC: T-104 merged (A/B toggle keeps the playhead running, ADR-101; review round 2 APPROVE; tester Linux PASS + mutations); in progress until Windows CI confirms AC2.
- 2026-12-21 UTC: T-105 merged (PM request: Connect AI temporary Claude Code session, ADR-102; review APPROVE + minors fixed; tester Linux PASS incl. PowerShell 7 on Linux); in progress until Windows CI runs the PowerShell test.
- 2026-12-22 UTC: develop CI c2412b5 (run 50914326510): macOS and Linux green (T-103 AC1 evidence); Windows failed at the new T-105 PowerShell step (temp path mismatch in the test, attempt 1) before build/tests, so T-104 Windows evidence is still missing.
- 2026-12-22 UTC: T-103, T-104, T-105 done (CI evidence: runs 50914326510, 50941340993, 50947737325). Tester found rare timing flakes in T-080/T-104 tests under repeated runs -> new task T-106.
- 2026-12-22 UTC: T-084 merged (MP3 export, ADR-103; review APPROVE; tester Linux PASS incl. ffmpeg cross-check + 5 mutations); in progress until Windows CI confirms AC3.
- 2026-12-22 UTC: T-071 done (track inputs/arm/monitoring, ADR-104; review CHANGES_REQUESTED (armed without input after undo) fixed, re-review APPROVE, tester PASS 607/607 + 4 mutations).
- 2026-12-22 UTC: T-084 done (Windows/Linux CI evidence run 50955476148).
- 2026-12-22 UTC: T-073 done (audio recording, ADR-105; review CHANGES_REQUESTED (take lost on track.delete / shutdown) fixed, re-review APPROVE, tester PASS 629/629 + mutations per AC).
- 2026-12-22 UTC: T-102 done (live automation drags, ADR-106; two review rounds fixed, re-review 2 APPROVE, tester PASS; rebased onto T-073 with a recording+gesture+undo test, ctest 636/636).
- 2026-12-22 UTC: T-074 done (MIDI recording, ADR-107; review APPROVE, minor fixes, tester PASS 646/646 + mutations). T-085 done (export dialog, ADR-108; review APPROVE, minor fixes, tester PASS, e2e 192). Native Browse… compiles only on Windows/macOS CI: checked by the next all-OS dispatch.
- 2026-12-22 UTC: T-075 done (recording UI, ADR-109; review APPROVE, minor fixes, tester PASS, e2e 199). CI: MSVC needed /bigobj for SchemaRoundTripTests (fixed); Windows T-062 spectrogram timing flaked (2.3 s > 2 s) → T-109.
- 2026-12-22 UTC: T-076 done (preferences dialog, ADR-110; review APPROVE, minor fixes incl. latency schema text, tester PASS; rebased onto T-075, e2e 204).
- 2026-12-22 UTC: T-087 done (M4 MCP scenario, ADR-111, test-only devDependency mpg123-decoder MIT/LGPL-2.1 wasm; tester PASS 6/6 + mutations). T-110 attempt 1/3: Windows CI repeat step failed 3/36 recording tests (record-start races: one-block early take, count-in take ended by keepPlaying, deferred-start test timing).
- 2026-12-22 UTC: T-109 done (spectrogram ~5x faster via vendored JUCE fallback FFT, ADR-112; Windows CI 10x evidence). T-110 attempt 2/3: one deferred-start test flaked (test race, fixed with a seam). Added T-111 (CRASH_TRACER lock inversion in the desktop app, from T-106).
- 2026-12-23 UTC: T-106 done (no RT threads in headless engines, ADR-113; tester PASS 50x with/without load). CI run 51190448062: Windows all green incl. recording repeat 43x10; macOS one recording correlation failure → T-112.
- 2026-12-23 UTC: T-110 done (ADR-114; Windows CI recording repeat 43x10 green). T-111 needs_decision: CRASH_TRACER patch works (AC2) but AC1 still flakes ~1/40 from another Tracktion RealTimeSpinLock (VolumeAndPanPlugin vcaTrackLock); asked PM whether to patch all Tracktion spin locks now or defer.
- 2026-12-23 UTC: T-111 decision (coordinator, per orchestrator recommendation; PM may override at M4 handoff): ship the CRASH_TRACER patch now as T-113, keep T-111 post-MVP for the remaining Tracktion spin waits.
- 2026-12-23 UTC: T-107 done (value gestures split like automation, ADR-115; tester PASS 667/667 + mutations).
- 2026-12-23 UTC: T-088 done (real-AI M4 scenario via bridge; checker PASS). develop CI: Linux e2e shared engine died once (run 51223164031) → T-114; Windows T-073 AC1 one-block lag (-256) recurred once after T-110 (likely Tracktion skipped blocks, fixed by T-112 once merged).
- 2026-12-23 UTC: T-108 done (partial recordings after a crash, ADR-116; tester PASS). T-114 implemented: JUCE Linux event-loop use-after-free when the last VST3 instance is destroyed (local build-tree patch).
- 2026-12-23 UTC: T-112 done (ADR-117; macOS CI recording repeat 45x10 green), T-113 done (ADR-118; all-OS CI green). Added T-115 (post-MVP).
- 2026-12-23 UTC: T-114 done (ADR-119, JUCE Linux event-loop patch; e2e 10x green). Windows one-block-early take still flakes → T-116.
- 2026-12-23 UTC: T-116 done (ADR-120, record start from stop holds the audio callback lock; Windows CI 2 runs green). M4 complete.
- 2026-12-23 UTC: T-117 done (ADR-121, ASIO on Windows with vendored GPLv3 ASIO SDK 2.3.5; PM feedback on the M4 build). Phase 2 scope in PRD; PM: do not start it until he says so.
