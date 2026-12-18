#!/usr/bin/env bash
# Start the autonomous orchestration loop in this checkout.
#   scripts/run-orchestrator.sh            interactive session as the orchestrator
#   scripts/run-orchestrator.sh --print    non-interactive (headless) run
# Stop the loop gracefully: touch .claude/STOP (remove it before the next run).
set -euo pipefail
root="$(git rev-parse --show-toplevel)"
cd "$root"
scripts/setup.sh >/dev/null
git switch develop
mkdir -p .claude/state
touch .claude/state/orchestrator-active
trap 'rm -f .claude/state/orchestrator-active' EXIT
if [[ "${1:-}" == "--print" ]]; then
  claude --agent orchestrator -p "Resume the orchestration loop per CLAUDE.md."
else
  claude --agent orchestrator
fi
