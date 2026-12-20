# T-025 parity check fixtures

Inputs for `test/mcpParity.test.ts`. They are analysed with the UI compiler options but are not part of
any type-checked program (several call commands that do not exist on purpose). `schema/` is a minimal
fixture schema with two `mcp: false` commands (`debug.dumpState`, `debug.flush`).
