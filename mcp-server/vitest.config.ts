import { defineConfig } from "vitest/config";

export default defineConfig({
  test: {
    include: ["test/**/*.test.ts"],
    globalSetup: ["test/globalSetup.ts"],
    // Integration tests start a real engine and MCP server processes.
    testTimeout: 60_000,
    hookTimeout: 90_000,
  },
});
