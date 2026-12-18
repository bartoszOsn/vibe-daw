import type { ConnectionStatus } from "../engine/rpcClient";

const labels: Record<ConnectionStatus, string> = {
  open: "Connected",
  connecting: "Connecting…",
  closed: "Disconnected",
};

export function ConnectionIndicator({ status, url }: { status: ConnectionStatus; url: string }) {
  return (
    <div
      className={`connection connection-${status}`}
      role="status"
      aria-label="Engine connection"
      data-status={status}
      title={url}
    >
      <span className="connection-dot" aria-hidden="true" />
      {labels[status]}
    </div>
  );
}
