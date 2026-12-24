/** Replaces the file at `path` in one step, never leaving it empty or partial (see replaceFile.mjs). */
export function replaceFile(path: string, contents: Buffer, rename?: (from: string, to: string) => void): Promise<void>;
