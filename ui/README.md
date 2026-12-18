# ui

Vibe DAW user interface: React + TypeScript (Vite). Runs inside the desktop WebView or in a plain
browser against the engine's WebSocket JSON-RPC server (ADR-003, ADR-018).

- Engine URL: `?engine=ws://127.0.0.1:PORT`, else `VITE_ENGINE_URL`, else `ws://127.0.0.1:7653`.
- All state comes from the engine: `project.get` on (re)connect, then `project.changed` snapshots.
  Buttons only send commands (`track.create`); they never change UI state themselves.
- `src/engine/rpcClient.ts` is the typed client (types from `@vibe-daw/schema`); the Playwright tests
  reuse it in Node as the "agent".

Scripts: `pnpm --filter ui dev | build | typecheck | lint | test:e2e`.

`test:e2e` builds the UI, starts `vibe-engine --headless --port 0` (`VIBE_ENGINE_BIN`, default
`build/linux-debug/bin/vibe-engine` from the repo root) and `vite preview` on free loopback ports,
and runs Playwright (Chromium, `@playwright/test` pinned to the locally installed browser build).
The AC3 screenshot is written to `ui/test-results/T-011-ui-skeleton.png` (the random engine port in
the footer is replaced by `ws://127.0.0.1:PORT` so the image is reproducible). The committed copy
`docs/reports/T-011-ui-skeleton.png` is refreshed only with `VIBE_UPDATE_SCREENSHOTS=1 pnpm --filter ui test:e2e`.

Origin note: the dev/preview servers bind 127.0.0.1, which the engine's localhost Origin policy
allows. The desktop WebView (T-012) will load the UI from its own origin (e.g. a custom scheme or
`file://`), so the engine policy must then be narrowed to that origin plus the dev server.
