// Bundles src/main.ts with everything it imports (the workspace package @vibe-daw/schema and the npm dependencies)
// into one self-contained file, dist/main.js, that runs with plain `node` without node_modules (T-100). The desktop
// app ships this file (app/CMakeLists.txt copies it next to the executable / into the macOS app's Resources).
// dist/THIRD_PARTY_LICENSES.txt lists the license texts of the npm packages bundled into it.
import { build } from "esbuild";
import { Buffer } from "node:buffer";
import { spawnSync } from "node:child_process";
import { mkdirSync, readdirSync, readFileSync, renameSync, utimesSync, writeFileSync } from "node:fs";
import { dirname, join, relative, sep } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const dist = join(here, "dist");

// Generate the schema types first (schema/ts/generated is not checked in).
const codegen = spawnSync(process.execPath, [join(here, "..", "schema", "codegen", "run.mjs")], { stdio: "inherit" });
if (codegen.status !== 0) process.exit(codegen.status ?? 1);

const result = await build({
  entryPoints: [join(here, "src", "main.ts")],
  outfile: join(dist, "main.js"),
  bundle: true,
  platform: "node",
  format: "esm",
  target: "node22",
  sourcemap: true,
  metafile: true,
  write: false, // replaceFile() writes the files
  absWorkingDir: here, // metafile input paths are relative to it
  // ws loads these optional native speed-ups with require() inside try/catch; they are not installed, so ws uses
  // its JavaScript fallback.
  external: ["bufferutil", "utf-8-validate"],
  banner: {
    // CommonJS packages bundled into an ES module call require() for Node built-ins (e.g. ws: require("events")).
    js: [
      "#!/usr/bin/env node",
      'import { createRequire as __vibeCreateRequire } from "node:module";',
      "const require = __vibeCreateRequire(import.meta.url);",
    ].join("\n"),
  },
  logLevel: "warning",
});

mkdirSync(dist, { recursive: true });
replaceFile(join(dist, "THIRD_PARTY_LICENSES.txt"), Buffer.from(thirdPartyNotices(result.metafile)));
// main.js last: its time says that the build is up to date (tests/ai/lib/mcpStdio.mjs).
for (const name of ["main.js.map", "main.js"]) {
  const file = result.outputFiles.find((output) => output.path === join(dist, name));
  replaceFile(join(dist, name), Buffer.from(file.contents));
}

/**
 * Puts `contents` at `path` so that a server starting at the same moment never sees an empty or partial file: `node`
 * runs an empty main.js as a program that does nothing and exits with 0. tests/ai/run-scenario builds while other
 * tests start servers. An unchanged file only gets a new modification time.
 */
function replaceFile(path, contents) {
  let current;
  try {
    current = readFileSync(path);
  } catch (error) {
    if (error.code !== "ENOENT") throw error;
  }
  if (current?.equals(contents)) {
    const now = new Date();
    utimesSync(path, now, now);
    return;
  }
  const temporary = `${path}.${process.pid}.tmp`;
  writeFileSync(temporary, contents);
  renameSync(temporary, path);
}

/** The license texts of the npm packages whose files ended up in the bundle (from the esbuild metafile). */
function thirdPartyNotices(metafile) {
  const packageDirs = new Set();
  for (const input of Object.keys(metafile.inputs)) {
    const path = join(here, input);
    const parts = path.split(sep);
    const index = parts.lastIndexOf("node_modules");
    if (index < 0) continue;
    const nameParts = parts[index + 1]?.startsWith("@") ? 2 : 1;
    packageDirs.add(parts.slice(0, index + 1 + nameParts).join(sep));
  }
  const sections = [...packageDirs]
    .map((dir) => {
      const pkg = JSON.parse(readFileSync(join(dir, "package.json"), "utf8"));
      const licenseFile = readdirSync(dir).find((name) => /^(licen[cs]e|copying)(\.|$)/i.test(name));
      if (!licenseFile) throw new Error(`no license file in ${relative(here, dir)} (bundled into dist/main.js)`);
      const text = readFileSync(join(dir, licenseFile), "utf8").trim();
      return { title: `${pkg.name} ${pkg.version} (${pkg.license ?? "see below"})`, text };
    })
    .sort((a, b) => a.title.localeCompare(b.title));
  const header =
    "Vibe DAW MCP server (main.js) - GPL-3.0-only, see LICENSE.txt of Vibe DAW.\n" +
    "main.js bundles the following third-party packages; their licenses follow.\n";
  return [header, ...sections.map((s) => `${"=".repeat(78)}\n${s.title}\n${"=".repeat(78)}\n\n${s.text}\n`)].join("\n");
}
