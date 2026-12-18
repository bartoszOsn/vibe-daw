// Builds dist/main.js once before the tests, so the integration tests run the real server bundle.
import { spawnSync } from "node:child_process";
import { mcpServerDir } from "./helpers.js";

export default function setup(): void {
  const result = spawnSync(process.execPath, ["build.mjs"], { cwd: mcpServerDir, stdio: "inherit" });
  if (result.status !== 0) throw new Error(`building the MCP server failed (exit code ${result.status})`);
}
