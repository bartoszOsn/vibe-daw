import { readFileSync, renameSync, rmSync, utimesSync, writeFileSync } from "node:fs";
import { setTimeout as sleep } from "node:timers/promises";

/** On Windows, renaming over a file fails with one of these for as long as another process has it open. */
const busyCodes = new Set(["EPERM", "EACCES", "EBUSY"]);
/** Waits before the second and later attempts, about 3 s in total. */
const retryDelaysMs = [10, 20, 50, 100, 200, 300, 400, 500, 700, 700];

/**
 * Puts `contents` at `path` so that a server starting at the same moment never sees an empty or partial file: `node`
 * runs an empty main.js as a program that does nothing and exits with 0. tests/ai/run-scenario builds while other
 * tests start servers. An unchanged file only gets a new modification time. If the file cannot be replaced, it stays
 * as it was, the temporary file is removed and the error is thrown. `rename` is for tests.
 */
export async function replaceFile(path, contents, rename = renameSync) {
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
  try {
    writeFileSync(temporary, contents);
    await renameWithRetries(temporary, path, rename);
  } catch (error) {
    rmSync(temporary, { force: true });
    throw error;
  }
}

async function renameWithRetries(from, to, rename) {
  for (let attempt = 0; ; ++attempt) {
    try {
      rename(from, to);
      return;
    } catch (error) {
      if (!busyCodes.has(error.code) || attempt >= retryDelaysMs.length) throw error;
      await sleep(retryDelaysMs[attempt]);
    }
  }
}
