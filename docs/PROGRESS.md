# Progress

Shared by both teams: project phase, questions for the PM and blocked tasks. A new session reads "Current state" first.
Keep "Current state" short (≤ 25 lines); what a team does day to day goes to its own file in `docs/progress/`.

## Current state
<!-- current-state:start -->
- Phase 1 (MVP, M0-M4) is complete; history in `docs/progress/phase-1.md`.
- Phase 2 (PRD section 9) is running since 2026-12-23 (PM's go-ahead). It is done in one go: no interim builds for the PM, one build and one checklist at the end (team A prepares the handoff).
- Tasks are in Notion since 2026-12-25, phase `P2` (rules and link: `docs/BACKLOG.md`). Plan, conventions and suggested team split: `docs/decisions/phase-2-plan.md`.
- Phases 3 and 4 are not ordered yet. The PM's consent to merge to `main` covered only the MVP.
- What each team is doing now: `docs/progress/team-a.md` and `docs/progress/team-b.md`. Read your own team's file first.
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
| Q15 | 2026-12-23 | PRD, propozycja nowego punktu 9.18 „Sterowanie odtwarzaniem” (według wiadomości Bartka z 23.12): Play zmienia się podczas grania w Pauzę, która zatrzymuje w bieżącym miejscu. Stop podczas grania wraca do miejsca, z którego zaczęto grać, a Stop bez grania przechodzi na początek utworu. Przyciski play, stop i record klawiatur MIDI (KeyLab Essential 88 i inne modele używające popularnych standardów) działają jak przyciski w UI. Do sekcji 5 („później”) dochodzi: przypisywanie dowolnych przycisków i pokręteł MIDI do funkcji i parametrów. | T-189, T-190 | Zakres zlecony przez Bartka 2026-12-23; czeka tylko wpis w PRD (plik zmienia PM) |

## Blocked tasks
| Task | Date | Reason | Attempts | What would unblock it |
|---|---|---|---|---|

## Session log
One file per team, so parallel teams never edit the same lines: `docs/progress/team-a.md`, `docs/progress/team-b.md`.
Phase 1 (MVP): `docs/progress/phase-1.md`.
