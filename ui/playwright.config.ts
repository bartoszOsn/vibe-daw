import { defineConfig, devices } from "@playwright/test";

// The global setup starts a headless engine (VIBE_ENGINE_BIN) and a `vite preview` server of the
// built UI on free ports and passes their URLs to the tests through environment variables.
// All tests share one engine, so they run serially; each test starts with project.new.
export default defineConfig({
  testDir: "./e2e",
  globalSetup: "./e2e/global-setup.ts",
  fullyParallel: false,
  workers: 1,
  forbidOnly: !!process.env["CI"],
  retries: 0,
  reporter: [["list"]],
  outputDir: "test-results",
  use: {
    ...devices["Desktop Chrome"],
    viewport: { width: 1280, height: 720 },
    trace: "off",
    screenshot: "only-on-failure",
  },
});
