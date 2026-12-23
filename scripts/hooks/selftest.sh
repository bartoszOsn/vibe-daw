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
# Fixture: reset the copied backlog to a pristine state, independent of real project progress.
find "$TMP/docs/reports" -name 'T-*.md' -delete
sed -i -E -e 's/^- Status: .*/- Status: todo/' -e 's/^- Attempts: .*/- Attempts: 0\/3/' -e 's/^  - \[x\] /  - [ ] /' "$TMP"/docs/backlog/T-*.md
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
check "stop blocked for orchestrator with ready tasks" block "$(stop_in orchestrator | python3 "$H/stop_continue.py")"
check "stop allowed for other sessions"                allow "$(stop_in '' | python3 "$H/stop_continue.py")"
touch .claude/STOP
check "stop allowed with STOP file"                    allow "$(stop_in orchestrator | python3 "$H/stop_continue.py")"
rm .claude/STOP
for i in 1 2 3; do stop_in orchestrator | python3 "$H/stop_continue.py" >/dev/null; done
check "loop guard allows stop without progress"        allow "$(stop_in orchestrator | python3 "$H/stop_continue.py" 2>/dev/null)"

# Session start
out="$(echo "{\"cwd\":\"$TMP\",\"source\":\"startup\"}" | python3 "$H/session_start.py")"
if [[ "$out" == *"Ready tasks"* && "$out" == *"T-001"* ]]; then echo "ok   session start context"; else echo "FAIL session start context"; fail=1; fi

# Backlog tool
B="python3 $TMP/scripts/backlog.py"
$B validate >/dev/null && echo "ok   backlog validate" || { echo "FAIL backlog validate"; fail=1; }
if $B set T-001 done 2>/dev/null; then echo "FAIL done without report accepted"; fail=1; else echo "ok   done without report refused"; fi
cat > docs/reports/T-001.md <<'R'
Review: APPROVE
Verdict: PASS
| AC1 | PASS | build log |
| AC2 | PASS | output |
| AC3 | PASS (deferred to PM) | n/a |
R
$B set T-001 done >/dev/null && echo "ok   done with PASS report accepted" || { echo "FAIL done with report refused"; fail=1; }
$B validate >/dev/null && echo "ok   validate after done" || { echo "FAIL validate after done"; fail=1; }
$B ready | grep -q "T-002" && echo "ok   T-002 ready after T-001 done" || { echo "FAIL T-002 not ready"; fail=1; }
if $B claim T-002 team-x 2>/dev/null; then echo "FAIL claim by unknown team accepted"; fail=1; else echo "ok   claim by unknown team refused"; fi
$B claim T-002 team-a >/dev/null && $B show T-002 | grep -q "Owner: team-a" && echo "ok   claim sets the owner" || { echo "FAIL claim"; fail=1; }
if $B claim T-002 team-b 2>/dev/null; then echo "FAIL task claimed twice"; fail=1; else echo "ok   second claim refused"; fi
$B validate >/dev/null && echo "ok   validate after claim" || { echo "FAIL validate after claim"; fail=1; }
$B attempt T-002 >/dev/null; $B attempt T-002 >/dev/null; $B attempt T-002 >/dev/null
$B show T-002 | grep -q "Status: blocked" && echo "ok   3 failed attempts -> blocked" || { echo "FAIL attempts not blocking"; fail=1; }

# Merging a task needs green CI for its current code (stub `gh`: prints the commit CI "tested").
mkdir -p "$TMP/bin" && printf '#!/bin/sh\ncat "%s/ci-sha"\n' "$TMP" > "$TMP/bin/gh" && chmod +x "$TMP/bin/gh"
printf 'bin/\nci-sha\n.worktrees/\n' >> .git/info/exclude
git add -A && git -c core.hooksPath=/dev/null commit -qm "chore: selftest state"
W="$TMP/scripts/worktree.sh"
$W create T-003 >/dev/null 2>&1
(cd .worktrees/T-003 && echo 1 > code.txt && git add -A && git -c core.hooksPath=/dev/null commit -qm "feat(T-003): code")
: > ci-sha
if PATH="$TMP/bin:$PATH" $W merge T-003 >/dev/null 2>&1; then echo "FAIL merge without CI accepted"; fail=1; else echo "ok   merge without CI refused"; fi
git -C .worktrees/T-003 rev-parse HEAD > ci-sha
(cd .worktrees/T-003 && echo 2 > code.txt && git -c core.hooksPath=/dev/null commit -qam "fix(T-003): untested code")
if PATH="$TMP/bin:$PATH" $W merge T-003 >/dev/null 2>&1; then echo "FAIL merge of untested code accepted"; fail=1; else echo "ok   merge of code newer than CI refused"; fi
git -C .worktrees/T-003 rev-parse HEAD > ci-sha
(cd .worktrees/T-003 && echo r > docs/reports/T-003.md && git add -A && git -c core.hooksPath=/dev/null commit -qm "docs: report")
if PATH="$TMP/bin:$PATH" $W merge T-003 >/dev/null 2>&1 && [[ "$(git diff --cached --name-only | sort | tr '\n' ' ')" == "code.txt docs/reports/T-003.md " ]]; then
  echo "ok   merge with green CI plus report accepted"; else echo "FAIL merge with green CI refused"; fail=1; fi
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
