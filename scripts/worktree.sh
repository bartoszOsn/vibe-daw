#!/usr/bin/env bash
# Worktree management for parallel task implementation.
#
#   scripts/worktree.sh create T-012   -> .worktrees/T-012 on new branch task/T-012 from develop
#   scripts/worktree.sh sync   T-012   -> rebase task/T-012 onto current develop (aborts on conflict)
#   scripts/worktree.sh merge  T-012   -> sync, then squash-merge into develop (staged, not committed)
#   scripts/worktree.sh remove T-012   -> delete worktree and branch
#   scripts/worktree.sh list
#
# Run from the main checkout (on branch develop). The orchestrator commits after `merge`.
set -euo pipefail

ROOT="$(git rev-parse --show-toplevel)"
cd "$ROOT"
INTEGRATION_BRANCH="develop"
WT_DIR="$ROOT/.worktrees"

die() { echo "ERROR: $*" >&2; exit 1; }

[[ $# -ge 1 ]] || die "usage: $0 create|sync|merge|remove|list [T-NNN]"
cmd="$1"
id="${2:-}"
if [[ "$cmd" != "list" ]]; then
  [[ "$id" =~ ^T-[0-9]{3}$ ]] || die "task id must look like T-012"
fi
branch="task/$id"
path="$WT_DIR/$id"

require_main_checkout_on_develop() {
  local current
  current="$(git rev-parse --abbrev-ref HEAD)"
  [[ "$current" == "$INTEGRATION_BRANCH" ]] || die "main checkout must be on $INTEGRATION_BRANCH (is on $current)"
}

case "$cmd" in
  create)
    require_main_checkout_on_develop
    [[ -e "$path" ]] && die "$path already exists"
    mkdir -p "$WT_DIR"
    git worktree add -b "$branch" "$path" "$INTEGRATION_BRANCH"
    echo "Worktree ready: $path (branch $branch from $INTEGRATION_BRANCH)"
    ;;
  sync)
    [[ -d "$path" ]] || die "no worktree $path"
    if [[ -n "$(git -C "$path" status --porcelain)" ]]; then
      die "$path has uncommitted changes; the developer must commit them first"
    fi
    if ! git -C "$path" rebase "$INTEGRATION_BRANCH"; then
      git -C "$path" rebase --abort || true
      die "rebase of $branch onto $INTEGRATION_BRANCH conflicts; ask the developer to resolve in $path"
    fi
    echo "$branch rebased onto $INTEGRATION_BRANCH"
    ;;
  merge)
    require_main_checkout_on_develop
    [[ -z "$(git status --porcelain --untracked-files=no)" ]] || die "main checkout has uncommitted changes"
    "$0" sync "$id"
    git merge --squash "$branch"
    echo "Squash-merged $branch into $INTEGRATION_BRANCH (staged). Now: backlog set done, update PROGRESS, commit."
    ;;
  remove)
    if [[ -d "$path" ]]; then
      git worktree remove --force "$path"
    fi
    git branch -D "$branch" 2>/dev/null || true
    git worktree prune
    echo "Removed $path and $branch"
    ;;
  list)
    git worktree list
    ;;
  *)
    die "unknown command $cmd"
    ;;
esac
