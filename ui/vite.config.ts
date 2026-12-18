import react from "@vitejs/plugin-react";
import { defineConfig } from "vite";

// Bind to loopback only: the engine accepts connections from localhost origins (ADR-018).
export default defineConfig({
  plugins: [react()],
  server: { host: "127.0.0.1", port: 5173 },
  preview: { host: "127.0.0.1", port: 4173 },
  build: { target: "es2022" },
});
