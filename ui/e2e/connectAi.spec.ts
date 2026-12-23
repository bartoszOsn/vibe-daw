// T-099 "Connect AI": the top bar button opens a dialog with setup instructions per AI client, built from
// app.getMcpInfo; Escape closes it and gives the focus back; the JSON is valid and the copy button puts it on the
// clipboard. Screenshot for the report (AC4).
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import { engineUrl, expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-099");

const dialog = (page: Page) => page.getByRole("dialog", { name: "Connect AI" });
const connectButton = (page: Page) => page.getByRole("button", { name: "Connect AI" });
/** The text of a snippet (the figure is named by its caption; the copy button is not part of the text). */
const snippetText = (scope: Locator, name: string) =>
  scope.getByRole("figure", { name, exact: true }).locator("pre").innerText();

async function openDialog(page: Page): Promise<void> {
  await openUi(page);
  await connectButton(page).click();
  await expect(dialog(page)).toBeVisible();
  await expect(dialog(page).getByRole("region", { name: "Other agents (JSON)" })).toBeVisible();
}

test("T-099 AC1 the Connect AI button opens a section per agent plus JSON; Escape closes it", async ({
  page,
  agent,
}) => {
  await agent.call("project.get", {});
  await openDialog(page);
  for (const name of ["Claude Desktop", "Claude Code", "ChatGPT (OpenAI Codex)", "Other agents (JSON)"]) {
    // exact: "Try it once in Claude Code" (T-105) also contains "Claude Code".
    await expect(dialog(page).getByRole("region", { name, exact: true })).toBeVisible();
  }
  await expect(dialog(page)).toContainText("Node.js 22");

  await page.keyboard.press("Escape");
  await expect(dialog(page)).toHaveCount(0);
  await expect(connectButton(page)).toBeFocused();

  // Keyboard only: Enter on the focused button opens it again.
  await page.keyboard.press("Enter");
  await expect(dialog(page)).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(dialog(page)).toHaveCount(0);
});

test("T-099 AC2 the JSON matches app.getMcpInfo and the copy button puts it on the clipboard", async ({
  page,
  context,
  agent,
}) => {
  await context.grantPermissions(["clipboard-read", "clipboard-write"]);
  const info = await agent.call("app.getMcpInfo", {});
  expect(info.engineUrl).toBe(engineUrl());
  expect(info.mcpServerPath).toBe(process.env["VIBE_E2E_MCP_SERVER"]);

  await openDialog(page);
  const section = dialog(page).getByRole("region", { name: "Other agents (JSON)" });
  const shown = await snippetText(section, "MCP JSON config");
  const config = JSON.parse(shown) as { mcpServers: Record<string, unknown> };
  expect(config.mcpServers["vibe-daw"]).toEqual({
    command: info.nodeCommand,
    args: [info.mcpServerPath],
    env: { VIBE_ENGINE_URL: info.engineUrl },
  });

  await section.getByRole("button", { name: "Copy MCP JSON config" }).click();
  await expect(section.getByRole("button", { name: "Copy MCP JSON config" })).toHaveText("Copied");
  await expect(section.getByText("MCP JSON config copied to the clipboard")).toHaveAttribute(
    "aria-live",
    "polite",
  );
  const copied = await page.evaluate(() => navigator.clipboard.readText());
  expect(JSON.parse(copied)).toEqual(config);

  // Read-only variant: --read-only under a second server name.
  await dialog(page)
    .getByRole("checkbox", { name: /Read-only/ })
    .check();
  const readOnly = JSON.parse(await snippetText(section, "MCP JSON config")) as {
    mcpServers: Record<string, { args: string[] }>;
  };
  expect(readOnly.mcpServers["vibe-daw-readonly"]?.args).toEqual([info.mcpServerPath, "--read-only"]);
});

test("T-099 AC2 copy falls back to a text area inside the dialog when the Clipboard API is refused", async ({
  page,
  context,
}) => {
  await context.grantPermissions(["clipboard-read", "clipboard-write"]);
  await openDialog(page);
  await page.evaluate(() => {
    navigator.clipboard.writeText = () => Promise.reject(new Error("refused by the test"));
  });
  const section = dialog(page).getByRole("region", { name: "Claude Code", exact: true });
  const copy = section.getByRole("button", { name: "Copy Claude Code command" });
  await copy.click();
  await expect(copy).toHaveText("Copied");
  await expect(copy).toBeFocused();
  expect(await page.evaluate(() => navigator.clipboard.readText())).toBe(
    await snippetText(section, "Claude Code command"),
  );
  await expect(dialog(page).locator("textarea")).toHaveCount(0);

  // No copy possible at all: "Copy failed", never "Copied".
  await page.evaluate(() => {
    document.execCommand = () => false;
  });
  await copy.click();
  await expect(copy).toHaveText("Copy failed");
  await expect(section.getByText(/Could not copy the Claude Code command/)).toHaveAttribute(
    "aria-live",
    "polite",
  );
});

test("T-099 review hints: node path, temporary engine port", async ({ page, agent }) => {
  const info = await agent.call("app.getMcpInfo", {});
  await openDialog(page);
  const tips = dialog(page).getByRole("region", { name: "If it does not work" });
  await expect(tips).toContainText(info.platform === "windows" ? "where node" : "which node");
  // The e2e engine listens on a random port, not 7653: the dialog says the config breaks after a restart.
  expect(new URL(info.engineUrl ?? "").port).not.toBe("7653");
  await expect(page.getByTestId("connect-port-warning")).toContainText("7653");
});

test("T-099 AC4 screenshot of the Connect AI dialog", async ({ page, agent }) => {
  await agent.call("project.get", {});
  await openDialog(page);
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "connect-ai-dialog.png") });
  await dialog(page).getByRole("region", { name: "Other agents (JSON)" }).scrollIntoViewIfNeeded();
  await page.screenshot({ path: resolve(reportDir, "connect-ai-dialog-json.png") });
});
