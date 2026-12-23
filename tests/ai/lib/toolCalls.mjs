// T-068: the tool calls an agent made during a real-AI scenario, read from its transcript, so a checker can
// assert *how* the agent worked (e.g. that it listened with an analysis tool), not only the end state.
//
// Two transcript formats are understood, line by line (JSON Lines; other lines are ignored):
//  - Claude Code `claude -p --output-format stream-json --verbose` (run-scenario.sh/.ps1 transcript.jsonl):
//    `{"type":"assistant","message":{"content":[{"type":"tool_use","id","name":"mcp__vibe-daw__<tool>","input"}]}}`
//    and the results `{"type":"user","message":{"content":[{"type":"tool_result","tool_use_id","is_error"}]}}`.
//    Only tools of the vibe-daw MCP server count (prefix `mcp__vibe-daw__`, stripped); other tools are ignored.
//  - The shell bridge's call log (tests/ai/mcp-call.mjs with $VIBE_AI_CALL_LOG / --log), one line per call:
//    `{"type":"bridge_call","tool":"<tool>","args":{...},"isError":false,"time":"<ISO 8601>"}`.
// Result: `[{ tool, args, ok }]` in call order; `ok` is true when a result without an error was seen
// (a stream-json tool_use without a tool_result, e.g. an interrupted run, is not ok).

export const MCP_TOOL_PREFIX = "mcp__vibe-daw__";
/** `type` of a bridge call log line. */
export const BRIDGE_CALL_TYPE = "bridge_call";

/** One bridge call log line (without the trailing newline). */
export function bridgeCallLine(tool, args, isError, time = new Date()) {
  return JSON.stringify({ type: BRIDGE_CALL_TYPE, tool, args, isError, time: time.toISOString() });
}

/** @returns {{ tool: string, args: unknown, ok: boolean }[]} */
export function parseToolCalls(text) {
  const calls = [];
  const byUseId = new Map();
  for (const line of String(text).split(/\r?\n/)) {
    const trimmed = line.trim().replace(/^\uFEFF/, ""); // PowerShell's Out-File may write a BOM
    if (trimmed === "") continue;
    let event;
    try {
      event = JSON.parse(trimmed);
    } catch {
      continue;
    }
    if (event === null || typeof event !== "object") continue;
    if (event.type === BRIDGE_CALL_TYPE && typeof event.tool === "string") {
      calls.push({ tool: event.tool, args: event.args ?? {}, ok: event.isError !== true });
      continue;
    }
    const content = Array.isArray(event.message?.content) ? event.message.content : [];
    if (event.type === "assistant") {
      for (const item of content) {
        if (item?.type !== "tool_use" || typeof item.name !== "string" || !item.name.startsWith(MCP_TOOL_PREFIX))
          continue;
        const call = { tool: item.name.slice(MCP_TOOL_PREFIX.length), args: item.input ?? {}, ok: false };
        calls.push(call);
        if (typeof item.id === "string") byUseId.set(item.id, call);
      }
    } else if (event.type === "user") {
      for (const item of content) {
        if (item?.type !== "tool_result") continue;
        const call = byUseId.get(item.tool_use_id);
        if (call) call.ok = item.is_error !== true;
      }
    }
  }
  return calls;
}
