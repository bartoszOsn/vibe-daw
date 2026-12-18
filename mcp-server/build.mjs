// Bundles src/main.ts (and the workspace package @vibe-daw/schema) into dist/main.js.
// npm dependencies stay external and are loaded from node_modules at run time.
import { build } from "esbuild";
import { spawnSync } from "node:child_process";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));

// Generate the schema types first (schema/ts/generated is not checked in).
const codegen = spawnSync(process.execPath, [join(here, "..", "schema", "codegen", "run.mjs")], { stdio: "inherit" });
if (codegen.status !== 0) process.exit(codegen.status ?? 1);

await build({
  entryPoints: [join(here, "src", "main.ts")],
  outfile: join(here, "dist", "main.js"),
  bundle: true,
  platform: "node",
  format: "esm",
  target: "node22",
  sourcemap: true,
  external: ["@modelcontextprotocol/sdk", "@modelcontextprotocol/sdk/*", "ws"],
  banner: { js: "#!/usr/bin/env node" },
  logLevel: "warning",
});
