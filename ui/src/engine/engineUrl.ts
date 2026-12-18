// Engine WebSocket URL: ?engine=ws://127.0.0.1:PORT, else VITE_ENGINE_URL at build time, else the
// engine's default port (ADR-018).
export const DEFAULT_ENGINE_URL = "ws://127.0.0.1:7653";

export function resolveEngineUrl(search: string, envUrl: string | undefined): string {
  const fromQuery = new URLSearchParams(search).get("engine");
  if (fromQuery !== null && /^wss?:\/\//i.test(fromQuery)) return fromQuery;
  if (envUrl !== undefined && envUrl !== "") return envUrl;
  return DEFAULT_ENGINE_URL;
}
