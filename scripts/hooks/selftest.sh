#!/usr/bin/env bash
# Self-test for hook scripts and backlog tool. Runs in a temporary git repo; exits non-zero on failure.
set -euo pipefail
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
fail=0
check() { # name expected(deny|allow|block|pass) actual-output
  local name="$1" expected="$2" out="$3" got
  case "$out" in
    *'"permissionDecision": "deny"'*) got=deny ;;
    *'"decision": "block"'*) got=block ;;
    *) got=allow ;;
  esac
  [[ "$expected" == "pass" ]] && expected=allow
  if [[ "$got" == "$expected" ]]; then echo "ok   $name"; else echo "FAIL $name (expected $expected, got $got)"; fail=1; fi
}

cp -a "$SRC/scripts" "$SRC/docs" "$TMP/"
# Fixture: an archive with one finished task, independent of the real one.
find "$TMP/docs/reports" "$TMP/docs/backlog" -name 'T-*.md' -delete
mkdir -p "$TMP/docs/backlog"
cat > "$TMP/docs/backlog/T-001.md" <<'T'
# T-001: One
- Status: done
- Depends: none
- Attempts: 0/3
- Milestone: M0
- Description: text
- Acceptance:
  - [x] AC1: text
T
printf 'Review: APPROVE\nVerdict: PASS\n| AC1 | PASS | log |\n' > "$TMP/docs/reports/T-001.md"
mkdir -p "$TMP/.claude"
cd "$TMP"
git init -q -b main && git config user.email t@t && git config user.name t
git add -A && git -c core.hooksPath=/dev/null commit -qm "chore: init"
export CLAUDE_PROJECT_DIR="$TMP"
H="$TMP/scripts/hooks"

bash_in() { printf '{"cwd":"%s","tool_input":{"command":%s}}' "$TMP" "$(python3 -c 'import json,sys;print(json.dumps(sys.argv[1]))' "$1")"; }
file_in() { printf '{"cwd":"%s","agent_type":"%s","tool_input":{"file_path":"%s"}}' "$TMP" "$2" "$1"; }

# On main
check "commit on main denied"        deny  "$(bash_in 'git commit -m x' | python3 "$H/guard_bash.py")"
check "push without refspec on main" deny  "$(bash_in 'git push' | python3 "$H/guard_bash.py")"
git switch -q -c develop
check "push origin main denied"      deny  "$(bash_in 'git push origin main' | python3 "$H/guard_bash.py")"
check "push HEAD:main denied"        deny  "$(bash_in 'git push origin HEAD:main' | python3 "$H/guard_bash.py")"
check "force push denied"            deny  "$(bash_in 'git push --force origin develop' | python3 "$H/guard_bash.py")"
check "+refspec denied"              deny  "$(bash_in 'git push origin +develop' | python3 "$H/guard_bash.py")"
check "gh pr merge denied"           deny  "$(bash_in 'gh pr merge 3 --squash' | python3 "$H/guard_bash.py")"
check "--no-verify denied"           deny  "$(bash_in 'git commit --no-verify -m x' | python3 "$H/guard_bash.py")"
check "chained push to main denied"  deny  "$(bash_in 'git add -A && git push origin main' | python3 "$H/guard_bash.py")"
check "push develop allowed"         allow "$(bash_in 'git push origin develop' | python3 "$H/guard_bash.py")"
check "commit on develop allowed"    allow "$(bash_in 'git commit -m "docs: x"' | python3 "$H/guard_bash.py")"
check "ls allowed"                   allow "$(bash_in 'ls -la' | python3 "$H/guard_bash.py")"

check "PRD edit denied"              deny  "$(file_in "$TMP/docs/PRD.md" developer | python3 "$H/guard_files.py")"
check "PRD in worktree denied"       deny  "$(file_in "$TMP/.worktrees/T-001/docs/PRD.md" developer | python3 "$H/guard_files.py")"
check "settings.json denied"         deny  "$(file_in "$TMP/.claude/settings.json" orchestrator | python3 "$H/guard_files.py")"
check "hook script denied"           deny  "$(file_in "$TMP/scripts/hooks/x.py" developer | python3 "$H/guard_files.py")"
check "reviewer code edit denied"    deny  "$(file_in "$TMP/.worktrees/T-001/engine/a.cpp" reviewer | python3 "$H/guard_files.py")"
check "reviewer report allowed"      allow "$(file_in "$TMP/.worktrees/T-001/docs/reports/T-001.md" reviewer | python3 "$H/guard_files.py")"
check "tester code edit denied"      deny  "$(file_in "$TMP/.worktrees/T-001/engine/a.cpp" tester | python3 "$H/guard_files.py")"
check "tester acceptance allowed"    allow "$(file_in "$TMP/.worktrees/T-001/tests/acceptance/a.cpp" tester | python3 "$H/guard_files.py")"
check "orchestrator code denied"     deny  "$(file_in "$TMP/engine/a.cpp" orchestrator | python3 "$H/guard_files.py")"
check "orchestrator docs allowed"    allow "$(file_in "$TMP/docs/PROGRESS.md" orchestrator | python3 "$H/guard_files.py")"
check "developer code allowed"       allow "$(file_in "$TMP/.worktrees/T-001/engine/a.cpp" developer | python3 "$H/guard_files.py")"

# Stop hook
stop_in() { printf '{"cwd":"%s","agent_type":"%s"}' "$TMP" "$1"; }
rm -f .claude/state/stop-guard.json
mkdir -p .worktrees/T-001
check "stop blocked for orchestrator with a worktree"  block "$(stop_in orchestrator | python3 "$H/stop_continue.py")"
check "stop allowed for other sessions"                allow "$(stop_in '' | python3 "$H/stop_continue.py")"
touch .claude/STOP
check "stop allowed with STOP file"                    allow "$(stop_in orchestrator | python3 "$H/stop_continue.py")"
rm .claude/STOP
for i in 1 2 3; do stop_in orchestrator | python3 "$H/stop_continue.py" >/dev/null; done
check "loop guard allows stop without progress"        allow "$(stop_in orchestrator | python3 "$H/stop_continue.py" 2>/dev/null)"
rmdir .worktrees/T-001
check "stop without a worktree: check Notion first"    block "$(stop_in orchestrator | python3 "$H/stop_continue.py")"
check "second stop without a worktree allowed"         allow "$(stop_in orchestrator | python3 "$H/stop_continue.py" 2>/dev/null)"

# Session start
out="$(echo "{\"cwd\":\"$TMP\",\"source\":\"startup\"}" | python3 "$H/session_start.py")"
if [[ "$out" == *"Current state"* && "$out" == *"Notion"* ]]; then echo "ok   session start context"; else echo "FAIL session start context"; fail=1; fi

# Archive and report check
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; fail=1; }
accepts() { local name="$1"; shift; if "$@" >/dev/null 2>&1; then ok "$name"; else bad "$name"; fi; }
refuses() { local name="$1"; shift; if "$@" >/dev/null 2>&1; then bad "$name"; else ok "$name"; fi; }
B="python3 $TMP/scripts/backlog.py"
accepts "archive validates" $B validate
sed 's/T-001/T-002/; s/Status: done/Status: todo/' docs/backlog/T-001.md > docs/backlog/T-002.md
refuses "open task in the repo refused" $B validate
sed -i 's/Status: todo/Status: done/' docs/backlog/T-002.md
refuses "archived task without a report refused" $B validate
rm docs/backlog/T-002.md
refuses "check-done without a report" $B check-done T-003 2
printf 'Review: APPROVE\nVerdict: PASS\n| AC1 | PASS | log |\n| AC2 | PASS (deferred to PM) | n/a |\n' > docs/reports/T-003.md
accepts "check-done with a PASS report" $B check-done T-003 2
refuses "check-done with a criterion missing in the report" $B check-done T-003 3
refuses "check-done with too few criteria" $B check-done T-003 1
refuses "check-done without the number of criteria" $B check-done T-003
sed -i 's/| AC2 | PASS/| AC2 | FAIL/' docs/reports/T-003.md
refuses "check-done with a failed criterion" $B check-done T-003 2
rm docs/reports/T-003.md

# Two teams claim through the same origin. `gh` is a stub that prints the commit CI "tested".
mkdir -p "$TMP/bin" && printf '#!/bin/sh\ncat "%s/ci-sha"\n' "$TMP" > "$TMP/bin/gh" && chmod +x "$TMP/bin/gh"
printf 'bin/\nci-sha\n.worktrees/\norigin.git/\nteam-b/\n' >> .git/info/exclude
git add -A && git -c core.hooksPath=/dev/null commit -qm "chore: selftest state"
git init -q --bare -b develop origin.git && git remote add origin "$TMP/origin.git" && git push -q origin develop
git clone -q origin.git team-b && git -C team-b config user.email b@b && git -C team-b config user.name b
W="$TMP/scripts/worktree.sh"
team_b() { (cd "$TMP/team-b" && scripts/worktree.sh "$@"); }
last_ci_skip() { git --git-dir=origin.git log -1 --format=%s "task/$1" | grep -qF '[skip ci]'; }
refuses "create without a claim" $W create T-003
refuses "claim by an unknown team" $W claim T-003 team-x
accepts "claim" $W claim T-003 team-a
accepts "a claim does not start CI" last_ci_skip T-003
refuses "second claim by the other team" team_b claim T-003 team-b
refuses "release of the other team's task" team_b release T-003 team-b
accepts "release" $W release T-003 team-a
refuses "create after release" $W create T-003
echo n > n.txt && git add n.txt && git -c core.hooksPath=/dev/null commit -qm "chore: develop moves on" && git push -q origin develop
accepts "claim of a released task" team_b claim T-003 team-b
accepts "a claim starts from the current develop" git --git-dir=origin.git diff --quiet develop task/T-003
refuses "claim of a task the other team took after a release" $W claim T-003 team-a
accepts "release by team-b" team_b release T-003 team-b
git push -q origin develop:refs/heads/task/T-004
refuses "claim of a branch pushed before the move to Notion" team_b claim T-004 team-b
# The race itself: both have read the same state before either pushes.
race=0
for i in 5 6 7 8 9; do
  $W claim "T-00$i" team-a >/dev/null 2>&1 & a=$!
  team_b claim "T-00$i" team-b >/dev/null 2>&1 & b=$!
  wins=0; wait $a && wins=$((wins + 1)); wait $b && wins=$((wins + 1))
  [[ $wins -eq 1 ]] || race=1
done
accepts "exactly one team wins a simultaneous claim" test $race -eq 0

# Merging needs a PASS report and green CI for the current code.
report() { printf 'Review: APPROVE\nVerdict: %s\n| AC1 | %s | log |\n' "$1" "$1" > .worktrees/T-003/docs/reports/T-003.md; }
commit_task() { git -C .worktrees/T-003 add -A && git -C .worktrees/T-003 -c core.hooksPath=/dev/null commit -qm "$1"; }
merge() { PATH="$TMP/bin:$PATH" $W merge T-003 1; }
$W claim T-003 team-a >/dev/null && $W create T-003 >/dev/null 2>&1
echo 1 > .worktrees/T-003/code.txt && report PASS && commit_task "feat(T-003): code"
: > ci-sha
refuses "merge without CI" merge
git -C .worktrees/T-003 rev-parse HEAD > ci-sha
echo 2 > .worktrees/T-003/code.txt && commit_task "fix(T-003): untested code"
refuses "merge of code newer than CI" merge
git -C .worktrees/T-003 rev-parse HEAD > ci-sha
report FAIL && commit_task "docs: report"
refuses "merge with a FAIL report" merge
report PASS && echo "Checked again." >> .worktrees/T-003/docs/reports/T-003.md && commit_task "docs: report again"
refuses "merge without the number of criteria" env PATH="$TMP/bin:$PATH" $W merge T-003
merged() { merge && [[ "$(git diff --cached --name-only | sort | tr '\n' ' ')" == "code.txt docs/reports/T-003.md " ]]; }
accepts "merge with green CI plus report" merged
git reset -q --hard && $W remove T-003 >/dev/null 2>&1

# Git hooks
git config core.hooksPath scripts/githooks
echo x > f.txt && git add f.txt
if git commit -qm "bad message" 2>/dev/null; then echo "FAIL commit-msg accepted bad subject"; fail=1; else echo "ok   commit-msg rejects bad subject"; fi
if git commit -qm "feat: no task id" 2>/dev/null; then echo "FAIL commit-msg accepted feat without task"; fail=1; else echo "ok   commit-msg requires task id for feat"; fi
git commit -qm "chore: test commit" && echo "ok   valid commit accepted" || { echo "FAIL valid commit refused"; fail=1; }
git switch -q main
echo y > g.txt && git add g.txt
if git commit -qm "chore: on main" 2>/dev/null; then echo "FAIL pre-commit allowed commit on main"; fail=1; else echo "ok   pre-commit blocks main"; fi

exit $fail
