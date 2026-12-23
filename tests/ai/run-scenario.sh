#!/usr/bin/env bash
# T-037: runs a real-AI scenario with Claude Code and checks the result.
#
#   tests/ai/run-scenario.sh <name> [extra claude args...]     e.g. tests/ai/run-scenario.sh m1-loop
#
# 1. starts a headless engine on a free port (tests/ai/engine.sh) and prepares the scenario's starting project
#    (tests/ai/setup.mjs; only scenarios with a prepared project, e.g. m2-mix),
# 2. writes an MCP config with only the vibe-daw MCP server, connected to that engine,
# 3. runs `claude -p` non-interactively with the "## Prompt" section of tests/ai/<name>.md, isolated from this
#    repository: working directory in a fresh temp folder outside the repo (no CLAUDE.md from the repo or its
#    parents), `--setting-sources user` (no project/local settings or hooks), `--tools=` (no built-in tools)
#    and `--strict-mcp-config`, so the agent has only the vibe-daw MCP tools; the transcript (stream-json) is saved,
# 4. runs the checker (`node tests/ai/check.mjs <name> --transcript <transcript> [--baseline <setup baseline>]`)
#    against the engine and stops the engine.
# Exit code: 0 = checker passed, 1 = checker failed, 2 = setup or Claude failure.
#
# Environment: VIBE_ENGINE_BIN (engine binary), CLAUDE_BIN (default: claude), CLAUDE_MODEL (optional
# --model), VIBE_AI_OUT (output dir, default a new temp folder $TMPDIR/vibe-ai-<name>-<timestamp>-XXXXXX).
# Not run in CI: it needs a signed-in Claude Code (subscription or API key). See tests/ai/README.md.
set -uo pipefail

usage() {
  echo "usage: $0 <scenario> [extra claude args...]   (scenarios: tests/ai/*.md)" >&2
  exit 2
}
[[ $# -ge 1 && "$1" != -* ]] || usage
name="$1"
shift

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$here/../.." && pwd)"
[[ -f "$here/$name.md" ]] || { echo "no scenario file $here/$name.md" >&2; exit 2; }

claude_bin="${CLAUDE_BIN:-claude}"
command -v node >/dev/null || { echo "node (22.12+) is required" >&2; exit 2; }
command -v "$claude_bin" >/dev/null || { echo "Claude Code CLI '$claude_bin' not found (npm i -g @anthropic-ai/claude-code)" >&2; exit 2; }

tmp_root="${TMPDIR:-/tmp}"
if [[ -n "${VIBE_AI_OUT:-}" ]]; then
  out="$VIBE_AI_OUT"
  mkdir -p "$out" || exit 2
else
  out="$(mktemp -d "$tmp_root/vibe-ai-$name-$(date +%Y%m%d-%H%M%S)-XXXXXX")" || { echo "mktemp failed" >&2; exit 2; }
fi
out="$(cd "$out" && pwd)"
echo "[run-scenario] output: $out"

# The agent's working directory: always a fresh folder outside the repository (also when VIBE_AI_OUT points
# into it), because Claude Code loads CLAUDE.md from the working directory and every parent directory.
agent_cwd="$(mktemp -d "$tmp_root/vibe-ai-cwd-XXXXXX")" || { echo "mktemp failed" >&2; exit 2; }
agent_cwd="$(cd "$agent_cwd" && pwd)"
case "$agent_cwd/" in
  "$repo_root"/*)
    echo "the agent's working directory $agent_cwd is inside the repository; set TMPDIR outside it" >&2
    rmdir "$agent_cwd"
    exit 2
    ;;
esac

# Always (re)build the MCP server bundle (< 1 s), so a stale dist/ from an older checkout is never used.
server_entry="$repo_root/mcp-server/dist/main.js"
echo "[run-scenario] building the MCP server"
(cd "$repo_root/mcp-server" && node build.mjs) || { echo "MCP server build failed (run pnpm install)" >&2; rm -rf "$agent_cwd"; exit 2; }

engine_dir="$out/engine"
cleanup() {
  "$here/engine.sh" stop "$engine_dir"
  rm -rf "$agent_cwd"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
url="$("$here/engine.sh" start "$engine_dir")" || { echo "engine start failed" >&2; exit 2; }
echo "[run-scenario] engine: $url (pid $(cat "$engine_dir/engine.pid"))"

# On Windows (Git Bash) node needs a native path, not /c/...
native_path() { if command -v cygpath >/dev/null; then cygpath -w "$1"; else echo "$1"; fi; }

# T-058: the scenario's prepared project, if it has one (no-op for scenarios that start from an empty project).
node "$here/setup.mjs" "$name" --engine-url "$url" --dir "$(native_path "$out/setup")" | tee "$out/setup.txt"
[[ ${PIPESTATUS[0]} -eq 0 ]] || { echo "scenario setup failed" >&2; exit 2; }

mcp_config="$out/mcp-config.json"
SERVER_ENTRY="$(native_path "$server_entry")" ENGINE_URL="$url" node -e '
  const config = { mcpServers: { "vibe-daw": {
    command: "node",
    args: [process.env.SERVER_ENTRY],
    env: { VIBE_ENGINE_URL: process.env.ENGINE_URL },
  } } };
  process.stdout.write(JSON.stringify(config, null, 2) + "\n");' >"$mcp_config"

# T-088: --setup-dir fills in {{setupDir}} of prompts that refer to files of the prepared project (m4-versions).
node "$here/prompt.mjs" "$name" --setup-dir "$(native_path "$out/setup")" >"$out/prompt.txt" || exit 2

# --setting-sources user: no project/local settings (hooks, permissions) even if the cwd check above is
# bypassed; --tools= (empty list, one argument so it also survives PowerShell 5.1): no built-in tools
# (Bash, Read, ...), only the MCP tools of --mcp-config.
claude_args=(-p --mcp-config "$(native_path "$mcp_config")" --strict-mcp-config --setting-sources user --tools=
  --allowedTools "mcp__vibe-daw" --output-format stream-json --verbose)
[[ -n "${CLAUDE_MODEL:-}" ]] && claude_args+=(--model "$CLAUDE_MODEL")

echo "[run-scenario] running Claude Code (transcript: $out/transcript.jsonl)"
(cd "$agent_cwd" && "$claude_bin" "${claude_args[@]}" "$@" <"$out/prompt.txt" >"$out/transcript.jsonl" 2>"$out/claude.stderr")
claude_status=$?
echo "[run-scenario] claude exit code: $claude_status"
# The final answer of the agent (last "result" event of the stream).
node -e '
  const lines = require("fs").readFileSync(process.argv[1], "utf8").split("\n").filter(Boolean);
  for (const line of lines.reverse()) {
    try { const e = JSON.parse(line); if (e.type === "result") { console.log(e.result ?? JSON.stringify(e)); break; } } catch {}
  }' "$out/transcript.jsonl" | tee "$out/answer.txt"

echo "[run-scenario] checking"
# T-068: the checker also gets the transcript (the agent's tool calls) and the setup's baseline, if any.
check_args=(--engine-url "$url" --save "$(native_path "$out/state.json")" --transcript "$(native_path "$out/transcript.jsonl")")
for baseline in "$out"/setup/*-baseline.json; do
  [[ -f "$baseline" ]] && check_args+=(--baseline "$(native_path "$baseline")")
done
node "$here/check.mjs" "$name" "${check_args[@]}" | tee "$out/check.txt"
check_status=${PIPESTATUS[0]}

if [[ $claude_status -ne 0 ]]; then
  echo "[run-scenario] Claude Code failed (exit $claude_status); see $out/claude.stderr" >&2
  [[ $check_status -eq 0 ]] || exit 2
fi
echo "[run-scenario] results: $out"
exit "$check_status"
