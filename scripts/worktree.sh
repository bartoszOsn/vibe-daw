#!/usr/bin/env bash
# Worktree management for parallel task implementation.
#
#   scripts/worktree.sh claim  T-012 team-a -> take a ready task for a team: status, commit and push in one step
#   scripts/worktree.sh create T-012   -> .worktrees/T-012 on new branch task/T-012 from develop
#   scripts/worktree.sh sync   T-012   -> merge current develop into task/T-012 (aborts on conflict)
#   scripts/worktree.sh push   T-012   -> push task/T-012 to origin, which starts CI on Linux and Windows
#   scripts/worktree.sh ci     T-012 [--wait] -> CI state of the pushed commit; --wait blocks until it has finished
#   scripts/worktree.sh merge  T-012   -> require green CI, sync, squash-merge into develop (staged, not committed)
#   scripts/worktree.sh remove T-012   -> delete worktree and branch
#   scripts/worktree.sh list
#
# Run from the main checkout (on branch develop). The orchestrator commits after `merge`.
# `create` and `merge` first fast-forward develop to origin, because two teams push to it. Task branches are merged
# with develop, never rebased: they are pushed, and force pushes are forbidden.
set -euo pipefail

ROOT="$(git rev-parse --show-toplevel)"
cd "$ROOT"
INTEGRATION_BRANCH="develop"
WT_DIR="$ROOT/.worktrees"

die() { echo "ERROR: $*" >&2; exit 1; }

[[ $# -ge 1 ]] || die "usage: $0 claim|create|sync|push|ci|merge|remove|list [T-NNN]"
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

update_develop() {
  git remote get-url origin >/dev/null 2>&1 || return 0
  git pull -q --ff-only origin "$INTEGRATION_BRANCH" \
    || die "cannot fast-forward $INTEGRATION_BRANCH to origin; push or resolve your local commits first"
}

# The last CI run of a commit as "<status> <conclusion> <url>" (empty if there is none).
ci_run_of() {
  gh api "repos/{owner}/{repo}/actions/workflows/ci.yml/runs?head_sha=$1&per_page=1" \
    --jq '.workflow_runs[] | "\(.status) \(.conclusion) \(.html_url)"'
}

# Merging needs a green CI run of this branch with the same code: only documentation (e.g. the task report) may have
# been committed after the tested commit.
require_green_ci() {
  local head sha shas
  head="$(git -C "$path" rev-parse HEAD)"
  shas="$(gh api "repos/{owner}/{repo}/actions/workflows/ci.yml/runs?branch=$branch&status=success&per_page=20" \
    --jq '.workflow_runs[].head_sha')" || die "cannot read CI results from GitHub; $id is not merged without them"
  for sha in $shas; do
    git merge-base --is-ancestor "$sha" "$head" 2>/dev/null || continue
    if [[ "$sha" == "$head" ]] || python3 "$ROOT/scripts/ci/docs_only.py" "$sha" "$head" 2>/dev/null | grep -qx "code=false"; then
      echo "CI is green for $id (tested commit $sha)"
      return 0
    fi
  done
  die "no green CI run for the current code of $branch; run '$0 push $id', wait for CI and fix failures first"
}

case "$cmd" in
  claim)
    require_main_checkout_on_develop
    [[ -z "$(git status --porcelain --untracked-files=no)" ]] || die "main checkout has uncommitted changes"
    update_develop
    [[ "$(git rev-parse HEAD)" == "$(git rev-parse "origin/$INTEGRATION_BRANCH")" ]] || die "push your local commits first"
    python3 scripts/backlog.py claim "$id" "${3:-}"
    git commit -q -m "chore($id): start" -- docs/backlog
    if ! git push -q origin "$INTEGRATION_BRANCH"; then
      # Nobody has seen the claim commit: drop it, so the next claim starts from the other team's state.
      git reset -q --hard HEAD~1
      die "push rejected, $id is NOT claimed (the other team pushed first); run claim again or pick another task"
    fi
    ;;
  create)
    require_main_checkout_on_develop
    update_develop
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
    if ! git -C "$path" merge --no-edit "$INTEGRATION_BRANCH"; then
      git -C "$path" merge --abort || true
      die "merging $INTEGRATION_BRANCH into $branch conflicts; ask the developer to resolve in $path, then push for CI"
    fi
    echo "$branch is up to date with $INTEGRATION_BRANCH"
    ;;
  push)
    [[ -d "$path" ]] || die "no worktree $path"
    git -C "$path" push -u origin "$branch"
    ;;
  ci)
    [[ -d "$path" ]] || die "no worktree $path"
    sha="$(git rev-parse --verify -q "refs/remotes/origin/$branch")" || die "$branch is not pushed"
    # --wait: at most 60 minutes, one request every 30 seconds.
    for ((i = 0; i < 120; i++)); do
      run="$(ci_run_of "$sha")" || die "cannot read CI results from GitHub"
      if [[ "${3:-}" != "--wait" || "$run" == completed* ]]; then break; fi
      sleep 30
    done
    echo "${run:-no CI run yet} (commit $sha)"
    [[ "$run" == "completed success "* ]]
    ;;
  merge)
    require_main_checkout_on_develop
    [[ -z "$(git status --porcelain --untracked-files=no)" ]] || die "main checkout has uncommitted changes"
    [[ -d "$path" ]] || die "no worktree $path"
    require_green_ci
    update_develop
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
