// "Connect AI" (T-099): a small top bar button and a dialog with short instructions for connecting the Vibe DAW
// MCP server to Claude Desktop, Claude Code, OpenAI Codex (ChatGPT subscription, PM decision Q11) and any client
// that reads an `mcpServers` JSON config, plus a one-off Claude Code session that installs nothing (T-105). The
// snippets use the real values of the running engine (app.getMcpInfo). Not the full "connect to AI" wizard (PRD §5,
// post-MVP).
import { type ReactNode, useEffect, useId, useRef, useState } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import { DialogFrame } from "../files/DialogFrame";
import {
  claudeCodeCommand,
  claudeDesktopConfigPath,
  claudeSessionCommand,
  codexAddCommand,
  codexConfigPath,
  codexToml,
  DEFAULT_ENGINE_PORT,
  isEphemeralEnginePort,
  type McpInfo,
  mcpJsonConfig,
  mcpLaunch,
} from "./mcpConfig";

/**
 * Copies text; falls back to a hidden text area where the Clipboard API is missing or refused. The text area goes
 * into `container` (inside the modal dialog), so the dialog's focus trap does not pull the focus away from it.
 */
async function copyText(text: string, container: HTMLElement): Promise<void> {
  try {
    await navigator.clipboard.writeText(text);
    return;
  } catch {
    // Fall through to the selection-based copy below.
  }
  const area = document.createElement("textarea");
  area.value = text;
  area.setAttribute("readonly", "");
  area.setAttribute("aria-hidden", "true");
  area.tabIndex = -1;
  area.className = "connect-copy-buffer";
  const previousFocus = document.activeElement;
  container.append(area);
  try {
    area.focus();
    area.select();
    // Only a selection of the whole text in the focused area copies the right thing.
    const selected =
      document.activeElement === area && area.selectionStart === 0 && area.selectionEnd === text.length;
    // execCommand is deprecated but still the only fallback without the Clipboard API (older WebViews).
    if (!selected || !document.execCommand("copy")) throw new Error("the clipboard is not available");
  } finally {
    area.remove();
    if (previousFocus instanceof HTMLElement) previousFocus.focus();
  }
}

function Snippet({ label, text, testId }: { label: string; text: string; testId: string }) {
  const [copyState, setCopyState] = useState<"idle" | "copied" | "failed">("idle");
  const captionId = useId();
  const containerRef = useRef<HTMLElement>(null);
  useEffect(() => {
    if (copyState === "idle") return;
    const timer = window.setTimeout(() => setCopyState("idle"), 2000);
    return () => window.clearTimeout(timer);
  }, [copyState]);
  return (
    <figure ref={containerRef} className="connect-snippet" aria-labelledby={captionId} data-testid={testId}>
      <figcaption id={captionId} className="visually-hidden">
        {label}
      </figcaption>
      <pre>
        <code>{text}</code>
      </pre>
      <button
        type="button"
        className="connect-copy"
        aria-label={`Copy ${label}`}
        onClick={() => {
          const container = containerRef.current;
          if (container === null) return;
          copyText(text, container).then(
            () => setCopyState("copied"),
            () => setCopyState("failed"),
          );
        }}
      >
        {copyState === "copied" ? "Copied" : copyState === "failed" ? "Copy failed" : "Copy"}
      </button>
      <span className="visually-hidden" aria-live="polite">
        {copyState === "copied"
          ? `${label} copied to the clipboard`
          : copyState === "failed"
            ? `Could not copy the ${label}; select the text and copy it by hand`
            : ""}
      </span>
    </figure>
  );
}

function Section({ title, children }: { title: string; children: ReactNode }) {
  const headingId = useId();
  return (
    <section className="connect-section" aria-labelledby={headingId}>
      <h3 id={headingId}>{title}</h3>
      {children}
    </section>
  );
}

function Instructions({ info, engineUrl }: { info: McpInfo; engineUrl: string }) {
  const [readOnly, setReadOnly] = useState(false);
  const launch = mcpLaunch(info, { readOnly, fallbackEngineUrl: engineUrl });
  const json = mcpJsonConfig(launch);
  const { platform } = info;
  const quit = platform === "macos" ? "Quit Claude (Cmd+Q)" : "Quit Claude completely (also from the tray)";
  const whichNode = platform === "windows" ? "where node" : "which node";
  return (
    <>
      {info.mcpServerHint === undefined ? null : (
        <p className="connect-warning" role="note">
          {info.mcpServerHint}
        </p>
      )}
      {isEphemeralEnginePort(launch.env.VIBE_ENGINE_URL) ? (
        <p className="connect-warning" role="note" data-testid="connect-port-warning">
          The engine is not on its usual port {DEFAULT_ENGINE_PORT} this time (usually because another program
          uses it). The settings below name the current port and stop working when Vibe DAW starts on a
          different port: free port {DEFAULT_ENGINE_PORT}, restart Vibe DAW and open this dialog again.
        </p>
      ) : null}
      <label className="connect-readonly">
        <input type="checkbox" checked={readOnly} onChange={(event) => setReadOnly(event.target.checked)} />
        Read-only: the agent can look at and listen to the project but not change it (adds --read-only)
      </label>
      <div className="connect-sections">
        <Section title="Claude Desktop">
          <p>
            In Claude, open Settings &gt; Developer &gt; Edit Config (the file{" "}
            <code>{claudeDesktopConfigPath(platform)}</code>) and add this server to <code>mcpServers</code>.{" "}
            {quit} and start it again.
            {platform === "linux" ? " (Claude Desktop is made for Windows and macOS.)" : null}
          </p>
          <Snippet label="Claude Desktop config" text={json} testId="snippet-claude-desktop" />
        </Section>
        <Section title="Claude Code">
          <p>Run in a terminal, then check it with /mcp in a new Claude Code session:</p>
          <Snippet
            label="Claude Code command"
            text={claudeCodeCommand(launch, platform)}
            testId="snippet-claude-code"
          />
        </Section>
        <Section title="Try it once in Claude Code">
          <p>
            Starts one Claude Code session with Vibe DAW, ready for your prompts. Nothing is added to your
            Claude settings: after you quit Claude or close the terminal, Vibe DAW is not in your MCP list.
            Your own MCP servers stay available in the session.{" "}
            {platform === "windows"
              ? "Paste it into PowerShell (not Command Prompt). It hands the settings to Claude in a small temporary file in your Temp folder, which is normally removed when you quit Claude. That file is not an MCP setting, and it does no harm if it stays (for example when you close the window while Claude runs)."
              : "Paste it into a terminal (bash or zsh)."}
          </p>
          <Snippet
            label="temporary Claude Code session command"
            text={claudeSessionCommand(launch, platform)}
            testId="snippet-claude-session"
          />
          <p className="dialog-hint" data-testid="claude-session-name-hint">
            If you already added Vibe DAW to Claude Code for good (the command above), remove it first with{" "}
            <code>claude mcp remove {launch.name}</code>. Both use the name <code>{launch.name}</code>, so the
            old entry may clash with the temporary one.
          </p>
        </Section>
        <Section title="ChatGPT (OpenAI Codex)">
          <p>
            Codex (app, CLI or IDE extension) works with a ChatGPT plan and starts local MCP servers. Run in a
            terminal:
          </p>
          <Snippet
            label="Codex command"
            text={codexAddCommand(launch, platform)}
            testId="snippet-codex-command"
          />
          <p>
            Or add this to <code>{codexConfigPath(platform)}</code>, then restart Codex:
          </p>
          <Snippet label="Codex config.toml" text={codexToml(launch)} testId="snippet-codex-toml" />
          <p className="dialog-hint">ChatGPT chat itself cannot use local MCP servers yet.</p>
        </Section>
        <Section title="Other agents (JSON)">
          <p>
            Most MCP clients (Cursor, Windsurf, Cline …) accept this <code>mcpServers</code> JSON:
          </p>
          <Snippet label="MCP JSON config" text={json} testId="snippet-json" />
        </Section>
        <Section title="If it does not work">
          <ul className="connect-tips">
            <li>
              The agent cannot start <code>node</code> (for example Claude Desktop on macOS with Node.js from
              nvm or Homebrew): replace <code>node</code> with the full path that <code>{whichNode}</code>{" "}
              prints in a terminal.
            </li>
            {platform === "windows" ? (
              <li>
                PowerShell and Command Prompt change <code>$</code>, <code>`</code> and <code>%</code> inside
                double quotes. If a path contains one of them, use the JSON or config.toml instead of the
                command.
              </li>
            ) : null}
          </ul>
        </Section>
      </div>
    </>
  );
}

function ConnectAiDialog({
  client,
  status,
  engineUrl,
  onClose,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  engineUrl: string;
  onClose: () => void;
}) {
  const [info, setInfo] = useState<McpInfo | null>(null);
  const [loadError, setLoadError] = useState<string | null>(null);
  useEffect(() => {
    if (status !== "open") return;
    let current = true;
    client.call("app.getMcpInfo", {}).then(
      (result) => {
        if (current) setInfo(result);
      },
      (reason: unknown) => {
        if (current) setLoadError(reason instanceof Error ? reason.message : String(reason));
      },
    );
    return () => {
      current = false;
    };
  }, [client, status]);

  const body =
    info !== null ? (
      <Instructions info={info} engineUrl={engineUrl} />
    ) : (
      <p className="connect-status">
        {loadError !== null
          ? `Could not read the MCP settings from the engine: ${loadError}`
          : status === "open"
            ? "Loading…"
            : "Not connected to the engine."}
      </p>
    );

  return (
    <DialogFrame
      className="dialog connect-dialog"
      title="Connect AI"
      description={
        <>
          Let an AI agent use Vibe DAW through MCP. Needs Node.js 22.12 or newer on this computer
          (nodejs.org). Keep Vibe DAW open while the agent works: it connects to this engine at{" "}
          <code>{info?.engineUrl ?? engineUrl}</code>.
        </>
      }
      onCancel={onClose}
      onSubmit={onClose}
    >
      {body}
      <div className="dialog-buttons">
        <button type="submit" className="dialog-primary">
          Close
        </button>
      </div>
    </DialogFrame>
  );
}

/** The top bar button and its dialog; focus returns to the button when the dialog closes. */
export function ConnectAiButton({
  client,
  status,
  engineUrl,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  engineUrl: string;
}) {
  const [open, setOpen] = useState(false);
  const buttonRef = useRef<HTMLButtonElement>(null);
  // Focus moves back after the dialog has unmounted (its focus trap would pull it back while mounted).
  const wasOpen = useRef(false);
  useEffect(() => {
    if (wasOpen.current && !open) buttonRef.current?.focus();
    wasOpen.current = open;
  }, [open]);
  const close = (): void => setOpen(false);
  return (
    <>
      <button
        ref={buttonRef}
        type="button"
        className="connect-ai-button"
        aria-haspopup="dialog"
        title="How to connect an AI agent (MCP)"
        onClick={() => setOpen(true)}
      >
        Connect AI
      </button>
      {open ? (
        <ConnectAiDialog client={client} status={status} engineUrl={engineUrl} onClose={close} />
      ) : null}
    </>
  );
}
