import { defineConfig, devices } from "@playwright/test";

// Takes the screenshots of the user manual (docs/manual/images): `pnpm --filter ui manual:screenshots`.
// Not a test run and not part of CI; see docs/manual/MAINTAINING.md.
export default defineConfig({
  testDir: "./manual",
  globalSetup: "./e2e/global-setup.ts",
  fullyParallel: false,
  workers: 1,
  retries: 0,
  timeout: 90_000,
  reporter: [["list"]],
  outputDir: "test-results/manual",
  use: {
    ...devices["Desktop Chrome"],
    viewport: { width: 1360, height: 820 },
    deviceScaleFactor: 2,
    trace: "off",
    screenshot: "off",
  },
});
