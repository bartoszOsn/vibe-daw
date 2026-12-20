import { defineConfig } from "vitest/config";

// Unit tests (Node). The Playwright end-to-end tests live in e2e/ and run with `pnpm test:e2e`.
export default defineConfig({
  test: {
    include: ["test/**/*.test.ts"],
    environment: "node",
    // The parity check type-checks the whole UI program (a few seconds per analysis).
    testTimeout: 60_000,
  },
});
