/// <reference types="vite/client" />

interface ImportMetaEnv {
  /** Engine WebSocket URL used when the page has no ?engine= query parameter. */
  readonly VITE_ENGINE_URL?: string;
}
