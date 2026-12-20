#!/usr/bin/env bash
# T-037: start/stop a headless Vibe DAW engine for real-AI scenarios (Linux, macOS, Git Bash on Windows).
#
#   tests/ai/engine.sh start <dir>   # starts `vibe-engine --headless --port 0` in the background, waits for its
#                                    # VIBE_RPC_PORT=<n> line and prints the URL ws://127.0.0.1:<n>.
#                                    # <dir> gets engine.pid, engine.url, engine.log and an isolated home/.
#   tests/ai/engine.sh stop <dir>    # stops the engine started with that <dir> (only that process).
#
# Engine binary: $VIBE_ENGINE_BIN, else the first existing build/<preset>/bin[/Debug]/vibe-engine[.exe].
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

find_engine() {
  if [[ -n "${VIBE_ENGINE_BIN:-}" ]]; then
    [[ -x "$VIBE_ENGINE_BIN" ]] || { echo "VIBE_ENGINE_BIN=$VIBE_ENGINE_BIN is not executable" >&2; return 1; }
    echo "$VIBE_ENGINE_BIN"
    return
  fi
  local candidate
  for candidate in \
    build/linux-debug/bin/vibe-engine build/linux-release/bin/vibe-engine \
    build/macos-debug/bin/vibe-engine build/macos-release/bin/vibe-engine \
    build/windows-debug/bin/Debug/vibe-engine.exe build/windows-release/bin/Release/vibe-engine.exe \
    build/windows-ninja-debug/bin/vibe-engine.exe build/windows-debug/bin/vibe-engine.exe; do
    if [[ -x "$repo_root/$candidate" ]]; then
      echo "$repo_root/$candidate"
      return
    fi
  done
  echo "vibe-engine not found under $repo_root/build; build it (cmake --preset linux-debug &&" \
    "cmake --build --preset linux-debug) or set VIBE_ENGINE_BIN" >&2
  return 1
}

cmd_start() {
  local dir="$1"
  mkdir -p "$dir/home"
  dir="$(cd "$dir" && pwd)"
  if [[ -f "$dir/engine.pid" ]] && kill -0 "$(cat "$dir/engine.pid")" 2>/dev/null; then
    echo "an engine from $dir is already running (pid $(cat "$dir/engine.pid"))" >&2
    return 1
  fi
  local engine
  engine="$(find_engine)"
  : >"$dir/engine.log"
  # Isolated settings (ADR-019): the scenario never reads or writes the user's real engine settings.
  HOME="$dir/home" XDG_CONFIG_HOME="$dir/home/.config" APPDATA="$dir/home/AppData" \
    "$engine" --headless --port 0 </dev/null >"$dir/engine.log" 2>&1 &
  local pid=$!
  echo "$pid" >"$dir/engine.pid"
  local port="" waited=0
  while [[ -z "$port" ]]; do
    if ! kill -0 "$pid" 2>/dev/null; then
      echo "engine exited before listening; log:" >&2
      cat "$dir/engine.log" >&2
      rm -f "$dir/engine.pid"
      return 1
    fi
    if ((waited >= 600)); then
      echo "engine did not print VIBE_RPC_PORT within 60 s; log:" >&2
      cat "$dir/engine.log" >&2
      cmd_stop "$dir"
      return 1
    fi
    sleep 0.1
    waited=$((waited + 1))
    port="$(sed -n 's/^VIBE_RPC_PORT=\([0-9][0-9]*\).*/\1/p' "$dir/engine.log" | head -n 1 | tr -d '\r')"
  done
  echo "ws://127.0.0.1:$port" | tee "$dir/engine.url"
}

cmd_stop() {
  local dir="$1"
  [[ -f "$dir/engine.pid" ]] || return 0
  local pid
  pid="$(cat "$dir/engine.pid")"
  if kill -0 "$pid" 2>/dev/null; then
    kill -TERM "$pid" 2>/dev/null || true
    local waited=0
    while kill -0 "$pid" 2>/dev/null && ((waited < 150)); do
      sleep 0.1
      waited=$((waited + 1))
    done
    kill -0 "$pid" 2>/dev/null && kill -KILL "$pid" 2>/dev/null || true
  fi
  rm -f "$dir/engine.pid"
}

case "${1:-}" in
  start) [[ $# -eq 2 ]] || { echo "usage: $0 start <dir>" >&2; exit 2; }; cmd_start "$2" ;;
  stop) [[ $# -eq 2 ]] || { echo "usage: $0 stop <dir>" >&2; exit 2; }; cmd_stop "$2" ;;
  *) echo "usage: $0 start|stop <dir>" >&2; exit 2 ;;
esac
