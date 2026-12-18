// Runs generate.py with the first available Python 3 (python3, python, py -3), writing the TypeScript
// types to ../ts/generated. Used by the pnpm scripts of @vibe-daw/schema.
import { spawnSync } from "node:child_process";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const args = [join(here, "generate.py"), "--ts-out", join(here, "..", "ts", "generated")];
const candidates = [["python3"], ["python"], ["py", "-3"]];

for (const [cmd, ...pre] of candidates) {
  const r = spawnSync(cmd, [...pre, ...args], { stdio: "inherit" });
  if (r.error && r.error.code === "ENOENT") continue;
  process.exit(r.status ?? 1);
}
console.error("schema codegen: Python 3 not found (tried python3, python, py -3)");
process.exit(1);
