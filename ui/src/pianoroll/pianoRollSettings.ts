// Piano roll settings remembered between sessions. View-only UI state like the panel layout
// (layout/layoutState.ts), so it is kept in localStorage and not in the project.
import { useCallback, useState } from "react";
import { type GridChoice, gridOptions } from "./noteGrid";

export interface PianoRollSettings {
  /** The headphones switch: piano keys, drawn and moved notes sound. */
  notePreview: boolean;
  /** The grid list. */
  grid: GridChoice;
}

export const PIANO_ROLL_STORAGE_KEY = "vibe-daw.pianoRoll.v1";

export const defaultPianoRollSettings: PianoRollSettings = { notePreview: true, grid: "adaptive" };

/** Parses stored JSON; anything missing or invalid falls back to the default value of that field. */
export function parsePianoRollSettings(json: string | null): PianoRollSettings {
  let raw: unknown = null;
  try {
    raw = json === null ? null : JSON.parse(json);
  } catch {
    // Not JSON: use the defaults.
  }
  if (typeof raw !== "object" || raw === null) return defaultPianoRollSettings;
  const stored = raw as Partial<Record<keyof PianoRollSettings, unknown>>;
  return {
    notePreview:
      typeof stored.notePreview === "boolean" ? stored.notePreview : defaultPianoRollSettings.notePreview,
    grid:
      gridOptions.find((option) => option.choice === stored.grid)?.choice ?? defaultPianoRollSettings.grid,
  };
}

function load(): PianoRollSettings {
  try {
    return parsePianoRollSettings(window.localStorage.getItem(PIANO_ROLL_STORAGE_KEY));
  } catch {
    return defaultPianoRollSettings; // Storage disabled (e.g. privacy settings).
  }
}

/** The settings, and a stable function that changes and remembers some of them. */
export function usePianoRollSettings(): [PianoRollSettings, (change: Partial<PianoRollSettings>) => void] {
  const [settings, setSettings] = useState(load);
  const update = useCallback((change: Partial<PianoRollSettings>) => {
    const next = { ...load(), ...change };
    try {
      window.localStorage.setItem(PIANO_ROLL_STORAGE_KEY, JSON.stringify(next));
    } catch {
      // Storage full or disabled: the setting just is not remembered.
    }
    setSettings((current) => ({ ...current, ...change }));
  }, []);
  return [settings, update];
}
