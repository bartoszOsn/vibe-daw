// Entry point: `node dist/main.js [--engine-url <ws-url>] [--spawn-engine <path-to-vibe-engine>]`.
//
// stdout belongs to the MCP stdio transport; all diagnostics go to stderr.
import { parseArgs } from "node:util";
import { StdioServerTransport } from "@modelcontextprotocol/sdk/server/stdio.js";
import { DEFAULT_ENGINE_URL, EngineClient } from "./engineClient.js";
import { createMcpServer, type CommandTransport } from "./server.js";
import { SpawnedEngine } from "./spawnedEngine.js";

const USAGE = `Usage: vibe-daw-mcp [--engine-url <ws-url>] [--spawn-engine <path-to-vibe-engine>]

MCP server (stdio) for Vibe DAW.
  --engine-url <url>     Engine WebSocket URL (default: $VIBE_ENGINE_URL or ${DEFAULT_ENGINE_URL}).
  --spawn-engine <path>  Start "<path> --headless --port 0 --exit-on-stdin-eof" and connect to it
                         (ignores --engine-url). Also settable with $VIBE_SPAWN_ENGINE. The engine stops
                         with this server, also if the server is killed; if it crashes, the next tool
                         call reports engine_exited and starts a new engine.`;

function log(message: string): void {
  process.stderr.write(`[vibe-daw-mcp] ${message}\n`);
}

async function main(): Promise<void> {
  const { values } = parseArgs({
    options: {
      "engine-url": { type: "string" },
      "spawn-engine": { type: "string" },
      help: { type: "boolean", short: "h" },
    },
  });
  if (values.help) {
    process.stdout.write(`${USAGE}\n`);
    return;
  }

  let spawned: SpawnedEngine | undefined;
  // Whatever ends this process, a spawned engine must not outlive it. ("exit" handlers must be
  // synchronous; SIGKILL is covered by the engine's --exit-on-stdin-eof.)
  process.on("exit", () => spawned?.kill());
  process.on("uncaughtException", (error) => {
    log(`fatal: ${error.stack ?? error.message}`);
    process.exit(1);
  });
  process.on("unhandledRejection", (reason) => {
    log(`fatal: unhandled rejection: ${reason instanceof Error ? (reason.stack ?? reason.message) : String(reason)}`);
    process.exit(1);
  });

  let engine: CommandTransport & { close(): void };
  let engineUrl: string;
  const spawnPath = values["spawn-engine"] ?? process.env["VIBE_SPAWN_ENGINE"];
  if (spawnPath) {
    spawned = new SpawnedEngine(spawnPath, log);
    await spawned.start();
    engine = spawned;
    engineUrl = spawned.url ?? "(spawned)";
  } else {
    engineUrl = values["engine-url"] ?? process.env["VIBE_ENGINE_URL"] ?? DEFAULT_ENGINE_URL;
    engine = new EngineClient({ url: engineUrl });
  }

  const server = createMcpServer(engine);
  let shuttingDown = false;
  const shutdown = (): void => {
    if (shuttingDown) return;
    shuttingDown = true;
    engine.close();
    void server.close().finally(() => process.exit(0));
  };
  server.onclose = shutdown;
  process.stdin.on("end", shutdown);
  process.on("SIGINT", shutdown);
  process.on("SIGTERM", shutdown);
  process.on("SIGHUP", shutdown);

  await server.connect(new StdioServerTransport());
  log(`ready (engine: ${engineUrl})`);
}

main().catch((error: unknown) => {
  log(error instanceof Error ? error.message : String(error));
  process.exit(1);
});
