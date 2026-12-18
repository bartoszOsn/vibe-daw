#!/usr/bin/env bash
# One-time setup per clone: git hooks, executable bits, develop branch.
# Build dependencies (JUCE on Linux, Node, pnpm) are added here by task T-001.
set -euo pipefail
root="$(git rev-parse --show-toplevel)"
cd "$root"
git config core.hooksPath scripts/githooks
chmod +x scripts/*.sh scripts/githooks/* scripts/hooks/*.py scripts/backlog.py
if git show-ref --verify --quiet refs/remotes/origin/develop && ! git show-ref --verify --quiet refs/heads/develop; then
  git branch --track develop origin/develop
fi
echo "Setup done. Git hooks: scripts/githooks. Start work on branch 'develop'."
