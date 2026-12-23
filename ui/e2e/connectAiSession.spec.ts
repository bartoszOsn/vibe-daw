// T-105 "Connect AI": the "Try it once in Claude Code" section shows a command for the engine's platform that starts
// one Claude Code session with this MCP server (claude --mcp-config), built from app.getMcpInfo, with a copy button.
// Screenshot for the report (AC4).
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import { claudeSessionCommand, mcpLaunch } from "../src/connect/mcpConfig";
import { expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-105");

const dialog = (page: Page) => page.getByRole("dialog", { name: "Connect AI" });
const SECTION = "Try it once in Claude Code";
const LABEL = "temporary Claude Code session command";

async function openDialog(page: Page): Promise<void> {
  await openUi(page);
  await page.getByRole("button", { name: "Connect AI" }).click();
  await expect(dialog(page).getByRole("region", { name: SECTION })).toBeVisible();
}

test("T-105 AC1 the dialog shows the temporary session command for the platform with a copy button", async ({
  page,
  context,
  agent,
}) => {
  await context.grantPermissions(["clipboard-read", "clipboard-write"]);
  const info = await agent.call("app.getMcpInfo", {});
  expect(info.mcpServerPath).toBe(process.env["VIBE_E2E_MCP_SERVER"]);
  await openDialog(page);
  const section = dialog(page).getByRole("region", { name: SECTION });
  const snippet = section.getByRole("figure", { name: LABEL, exact: true });

  const expected = claudeSessionCommand(mcpLaunch(info, { fallbackEngineUrl: "unused" }), info.platform);
  const shown = await snippet.locator("pre").innerText();
  expect(shown).toBe(expected);
  // Built from app.getMcpInfo: the server path and the engine URL of this engine.
  expect(shown).toContain("claude --mcp-config ");
  for (const value of [info.mcpServerPath ?? "", info.engineUrl ?? ""]) {
    expect(shown).toContain(JSON.stringify(value).slice(1, -1));
  }
  await expect(section).toContainText(info.platform === "windows" ? "PowerShell" : "bash or zsh");
  await expect(section).toContainText("Nothing is added to your Claude settings");
  // Review finding 3: a permanent entry under the same name may clash with the temporary one.
  await expect(section.getByTestId("claude-session-name-hint")).toContainText("claude mcp remove vibe-daw");

  const copy = section.getByRole("button", { name: `Copy ${LABEL}` });
  await copy.click();
  await expect(copy).toHaveText("Copied");
  expect(await page.evaluate(() => navigator.clipboard.readText())).toBe(expected);

  // The read-only checkbox applies here too.
  await dialog(page)
    .getByRole("checkbox", { name: /Read-only/ })
    .check();
  await expect(snippet.locator("pre")).toHaveText(
    claudeSessionCommand(mcpLaunch(info, { readOnly: true, fallbackEngineUrl: "unused" }), info.platform),
  );
  await expect(snippet.locator("pre")).toContainText('"vibe-daw-readonly"');
});

test("T-105 AC4 screenshot of the temporary session command", async ({ page }) => {
  await openDialog(page);
  await dialog(page).getByRole("region", { name: SECTION }).scrollIntoViewIfNeeded();
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "connect-ai-temporary.png") });
});

/**
 * Rewrites the engine's app.getMcpInfo replies as a Windows engine would send them: `platform` is what the dialog
 * picks the PowerShell variant by, and the paths are Windows paths. The UI code itself is unchanged; only the
 * engine's answer is replaced, because the test engine runs on Linux.
 */
async function engineOnWindows(page: Page): Promise<void> {
  await page.routeWebSocket(/.*/, (ws) => {
    const server = ws.connectToServer();
    const mcpInfoIds = new Set<unknown>();
    ws.onMessage((message) => {
      if (typeof message === "string") {
        const request = JSON.parse(message) as { id?: unknown; method?: string };
        if (request.method === "app.getMcpInfo") mcpInfoIds.add(request.id);
      }
      server.send(message);
    });
    server.onMessage((message) => {
      if (typeof message !== "string") return ws.send(message);
      const reply = JSON.parse(message) as { id?: unknown; result?: Record<string, unknown> };
      if (reply.result === undefined || !mcpInfoIds.has(reply.id)) return ws.send(message);
      mcpInfoIds.delete(reply.id);
      reply.result = {
        ...reply.result,
        platform: "windows",
        nodeCommand: "node",
        mcpServerPath: "C:\\Program Files\\Vibe DAW\\mcp-server\\dist\\main.js",
      };
      ws.send(JSON.stringify(reply));
    });
  });
}

test("T-105 review screenshot of the temporary session command on Windows (PowerShell)", async ({ page }) => {
  await engineOnWindows(page);
  await openDialog(page);
  const section = dialog(page).getByRole("region", { name: SECTION });
  await expect(section).toContainText("Paste it into PowerShell");
  await expect(section.getByRole("figure", { name: LABEL, exact: true }).locator("pre")).toContainText(
    "try { claude --mcp-config $config }",
  );
  await section.scrollIntoViewIfNeeded();
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "connect-ai-temporary-windows.png") });
});
