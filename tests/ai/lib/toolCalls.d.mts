// Type declarations of toolCalls.mjs (for the Vitest tests in mcp-server/test/).
export interface ToolCall {
  /** Tool name without the `mcp__vibe-daw__` prefix. */
  tool: string;
  args: unknown;
  /** A result without an error was seen. */
  ok: boolean;
}

export const MCP_TOOL_PREFIX: string;
export const BRIDGE_CALL_TYPE: string;
export function bridgeCallLine(tool: string, args: unknown, isError: boolean, time?: Date): string;
export function parseToolCalls(text: string): ToolCall[];
