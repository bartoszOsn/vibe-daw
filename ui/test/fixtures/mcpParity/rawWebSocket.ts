// Engine traffic that bypasses the typed client.
export function bypass(url: string, impl: typeof WebSocket): void {
  const socket = new WebSocket(url);
  socket.send(JSON.stringify({ jsonrpc: "2.0", id: 1, method: "debug.dumpState" }));
  const other = new globalThis.WebSocket(url);
  other.close();
  void new impl(url);
}
