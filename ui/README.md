# ui

Vibe DAW user interface: React + TypeScript (Vite). Runs inside the desktop WebView or in a plain
browser against the engine's WebSocket JSON-RPC server (ADR-003, ADR-018).

- Engine URL: `?engine=ws://127.0.0.1:PORT`, else `VITE_ENGINE_URL`, else `ws://127.0.0.1:7653`.
- All state comes from the engine: `project.get` on (re)connect, then `project.changed` snapshots.
  Buttons only send commands (`track.create`); they never change UI state themselves.
- `src/engine/rpcClient.ts` is the typed client (types from `@vibe-daw/schema`); the Playwright tests
  reuse it in Node as the "agent".

Scripts: `pnpm --filter ui dev | build | typecheck | lint | test | test:e2e | check:mcp-parity`.

## UI-to-MCP parity check (T-025)

PRD §8: every UI operation is available through MCP. `scripts/mcpParity.ts` analyses the UI program
(`tsconfig.json`, i.e. `src/`) with the TypeScript compiler API and type checker and collects every engine
command the UI can send: `EngineClient.call(method, ...)`, `batchEntry(method, ...)` (edit.batch entries)
and object literals typed `BatchCommand`. It fails, naming the command and the call site, when a command is
not in `schema/commands/` or has `mcp: false` there. It runs in `pnpm test` (Vitest, `test/mcpParity.test.ts`,
also from the repo root) and in CI; `pnpm --filter ui check:mcp-parity` runs it alone.

The one exception are the commands in its list `subscriptions` (`live.watch`, `live.unwatch`, T-127): they only start and
stop notifications, which a tool call cannot receive. The list names the query that gives an agent the
same data (`live.getData`); the check fails if that is not a command with `mcp: true` that changes nothing.

Rules it enforces, so that no call escapes it:

- The method argument must be statically known: a string literal or a union of literals (a type parameter
  counts through its constraint, e.g. `<N extends "transport.play" | "transport.stop">`). A method typed
  `string` or the whole `CommandName` fails as `dynamic-method`.
- `EngineClient.call` and `batchEntry` may only be called directly; `const f = client.call`, `.bind` etc.
  fail as `escaping-reference`.
- No `new WebSocket(...)` or `WebSocket.send` outside `src/engine/rpcClient.ts` (`raw-websocket`); ESLint
  (`no-restricted-globals` / `no-restricted-properties` in `eslint.config.js`) rejects the `WebSocket`
  global in the rest of `src/` too.

Limits: batch entries built as untyped objects (`const e = { method: x }` without a `BatchCommand` type)
and method names forced through `as` casts are trusted as typed; `e2e/` is not analysed (the Playwright
tests act as the agent).

`test:e2e` builds the UI, starts `vibe-engine --headless --port 0` (`VIBE_ENGINE_BIN`, default
`build/linux-debug/bin/vibe-engine` from the repo root) and `vite preview` on free loopback ports,
and runs Playwright (Chromium, `@playwright/test` pinned to the locally installed browser build).
The AC3 screenshot is written to `ui/test-results/T-011-ui-skeleton.png` (the random engine port in
the footer is replaced by `ws://127.0.0.1:PORT` so the image is reproducible). The committed copy
`docs/reports/T-011-ui-skeleton.png` is refreshed only with `VIBE_UPDATE_SCREENSHOTS=1 pnpm --filter ui test:e2e`.

Origin note: the dev/preview servers bind 127.0.0.1, which the engine's localhost Origin policy
allows. The desktop WebView (T-012) will load the UI from its own origin (e.g. a custom scheme or
`file://`), so the engine policy must then be narrowed to that origin plus the dev server.

## Graphical device panels (T-163)

`src/panels/` is the base of every panel; the EQ (`src/panels/eq/`) and the compressor (`src/panels/compressor/`, live
drawings of its own) are the examples. A new panel is one module that exports a
`PanelDefinition` (device, the parameters it shows, width, component) and one line in `panelRegistry.ts`:

- The component has no props. `usePanel()` gives client, device, transport and permissions; `usePanelParameter(id)` binds a
  parameter: give the same result to the graph and to the number (`ParameterInput`), so both follow each other.
- `Graph` with two axes (`graphAxis.ts`) holds the layers: `SpectrumLayer` or another `LiveCanvas`, `GraphCurve`,
  `GraphMarker`, `GraphPoint`. `PanelNumbers` lists the numbers next to it.
- `GraphPoint` moves one or two parameters, and a third (or one of them) with the wheel. Drag, undo,
  keys, defaults and numbers are built in. With one parameter it is a slider for the keyboard and the wheel (up is more).
  `at` places a point whose drag does not follow the pointer (the compressor's ratio).
- `LiveCanvas` subscribes to live data only while the graph is on screen and draws without React. A drawing is an object with
  `receive` and `draw` (`SpectrumDrawing`).
- The number of a frequency parameter comes with the piano keyboard (`controls/FrequencyPicker`, T-162): `ParameterInput`, or a
  `ValueSlider` or `ValueKnob` with the `numberProps` of the parameter, shows it without further code. Leave about 80 px.
- A graph over time (T-165) uses `TimePanel`, `timeAxis` and `useAxisLength`: the axis is as long as its content needs and rests
  during a drag. `reach` of a point's parameter lets the drag go on outside such a graph. `GraphStems` draws single events.
- `EnvelopeGraph` (T-167) draws one or more ADSR envelopes, with points for the selected one; the synth's panel
  (`src/panels/synth/`) is the example, also for several graphs in one panel and for narrow numbers (`hideUnit`).
- The drum synth's panel (T-169, `src/panels/drumSynth/`) shows one part of the device at a time, so `parameterIds` lists more
  than is visible. It draws a waveform that the engine renders, and `presets` gives its preset menu texts of its own.
- `showNumbers={false}` on a `GraphPoint` leaves out its box of numbers, where the graph is too narrow for it.
- `PanelNumbers` dims a number that has no effect at the moment (`unused`).
- Parameters missing in `parameterIds` appear as the generic list below the panel.
- A curve computed in the UI needs a proof against the engine, such as `tests/unit/EqResponseTests.cpp` with
  `test/eqResponse.test.ts`; `tests/support/DeviceMeasurement.h` does the measuring.
