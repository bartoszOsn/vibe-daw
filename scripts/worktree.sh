#!/usr/bin/env bash
# Worktree management for parallel task implementation.
#
#   scripts/worktree.sh claim  T-012 team-a -> take a task for a team; refuses if the other team has it
#   scripts/worktree.sh release T-012 team-a -> give the task back, so any team can claim it again
#   scripts/worktree.sh create T-012   -> .worktrees/T-012 on the claimed branch task/T-012
#   scripts/worktree.sh sync   T-012   -> merge current develop into task/T-012 (aborts on conflict)
#   scripts/worktree.sh push   T-012   -> push task/T-012 to origin, which starts CI on Linux and Windows
#   scripts/worktree.sh ci     T-012 [--wait] -> CI state of the pushed commit; --wait blocks until it has finished
#   scripts/worktree.sh merge  T-012 4 -> require green CI and a PASS report for all 4 acceptance criteria, sync,
#                                         squash-merge into develop (staged, not committed)
#   scripts/worktree.sh remove T-012   -> delete worktree and branch
#   scripts/worktree.sh list
#
# Run from the main checkout (on branch develop). The orchestrator commits after `merge`.
# Tasks and their statuses live in Notion (docs/BACKLOG.md), which has no "change only if unchanged" write. The claim is
# therefore a commit pushed to task/T-NNN: of two teams that claim at once, git rejects the second push. The message of
# the last claim/release commit on the branch says who has the task.
#
# `merge` first fast-forwards develop to origin, because two teams push to it. Task branches are merged
# with develop, never rebased: they are pushed, and force pushes are forbidden.
set -euo pipefail

ROOT="$(git rev-parse --show-toplevel)"
cd "$ROOT"
INTEGRATION_BRANCH="develop"
WT_DIR="$ROOT/.worktrees"

die() { echo "ERROR: $*" >&2; exit 1; }

[[ $# -ge 1 ]] || die "usage: $0 claim|release|create|sync|push|ci|merge|remove|list [T-NNN]"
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

require_team() { [[ "$1" == "team-a" || "$1" == "team-b" ]] || die "unknown team '$1'; use team-a or team-b"; }

# Fetches task/T-NNN and develop. Sets `tip` (empty: no such branch on origin) and `owner`: team-a, team-b,
# "released", or "unknown" for a branch without a claim commit (pushed before the move to Notion).
read_claim() {
  local remote marker
  remote="$(git ls-remote --heads origin "refs/heads/$branch")" || die "cannot read $branch from origin"
  git fetch -q origin "+refs/heads/$INTEGRATION_BRANCH:refs/remotes/origin/$INTEGRATION_BRANCH" || die "cannot fetch"
  tip="" owner=""
  [[ -n "$remote" ]] || return 0
  git fetch -q origin "+refs/heads/$branch:refs/remotes/origin/$branch" || die "cannot fetch $branch"
  tip="$(git rev-parse "refs/remotes/origin/$branch")"
  marker="$(git log -1 --first-parent --format=%s --extended-regexp \
    --grep="^chore\($id\): (claim|release) team-[ab] " "$tip")"
  case "$marker" in
    *": claim team-a "*) owner=team-a ;;
    *": claim team-b "*) owner=team-b ;;
    *": release "*) owner=released ;;
    *) owner=unknown ;;
  esac
}

# Pushes an extra commit to task/T-NNN: push_marker "<message>" <tree> <parent>...
push_marker() {
  local message="$1" tree="$2" parents=() commit parent
  shift 2
  for parent in "$@"; do parents+=(-p "$parent"); done
  # [skip ci]: a claim has no code to test.
  commit="$(git commit-tree "$tree^{tree}" "${parents[@]}" -m "chore($id): $message [skip ci]")"
  git push -q origin "$commit:refs/heads/$branch"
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
    team="${3:-}"
    require_team "$team"
    read_claim
    [[ -z "$tip" || "$owner" == "released" ]] \
      || die "REFUSED: $id is taken ($branch on origin, owner: $owner); pick another task"
    # A released branch keeps its old commits in the history, but the task starts from the current develop.
    push_marker "claim $team" "origin/$INTEGRATION_BRANCH" ${tip:+"$tip"} "origin/$INTEGRATION_BRANCH" \
      || die "REFUSED: $id is NOT claimed (the other team was first, or the push failed); see the message above"
    echo "$id is claimed by $team. Now set Status and Zespół in Notion, then: $0 create $id"
    ;;
  release)
    team="${3:-}"
    require_team "$team"
    read_claim
    [[ -n "$tip" ]] || die "$branch is not on origin; there is nothing to release"
    [[ "$owner" != "released" ]] || die "$id is already released"
    [[ "$owner" == "$team" || "$owner" == "unknown" ]] || die "REFUSED: $id belongs to $owner"
    push_marker "release $team" "$tip" "$tip" || die "push failed, $id is NOT released"
    echo "$id is released. Now update its Status in Notion."
    ;;
  create)
    require_main_checkout_on_develop
    [[ -e "$path" ]] && die "$path already exists"
    read_claim
    [[ -n "$tip" && "$owner" != "released" ]] || die "$id is not claimed; run '$0 claim $id <team>' first"
    mkdir -p "$WT_DIR"
    git worktree add -q -b "$branch" "$path" "origin/$branch"
    echo "Worktree ready: $path (branch $branch, owner: $owner)"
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
    VIBE_REPO_ROOT="$path" python3 scripts/backlog.py check-done "$id" "${3:-}" || die "$id is not merged"
    require_green_ci
    update_develop
    "$0" sync "$id"
    git merge --squash "$branch"
    echo "Squash-merged $branch into $INTEGRATION_BRANCH (staged). Now: update progress, commit, push, set Zrobione in Notion."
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
