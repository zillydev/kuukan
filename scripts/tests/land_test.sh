#!/usr/bin/env bash
# Offline tests for scripts/land.sh on a throwaway repo.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }
expect() {
  local name=$1 p miss=""
  shift
  for p in "$@"; do
    if [[ "$p" == !* ]]; then ! grep -qE -- "${p#!}" <<<"$out" || miss+=" has:${p#!}"; else grep -qE -- "$p" <<<"$out" || miss+=" lacks:$p"; fi
  done
  if [[ -z "$miss" ]]; then ok "$name"; else fail "$name ($miss)"$'\n'"$out"; fi
}

REPO="$T/repo"
mkdir -p "$REPO/scripts" "$REPO/spacesd/src" "$T/vmstate" "$T/bin" "$T/agents" "$T/cfg"
for c in make launchctl yabai sketchybar skhd; do
  printf '#!/bin/sh\necho "$0 $*" >>"%s/ran"\n[ "$(basename "$0")" != "${FAIL:-}" ]\n' "$T" >"$T/bin/$c"
  chmod +x "$T/bin/$c"
done
git -C "$T" init -q -b main repo
cp "$ROOT/scripts/land.sh" "$REPO/scripts/land.sh"
cp "$ROOT/scripts/live.sh" "$REPO/scripts/live.sh"
chmod +x "$REPO/scripts/land.sh" "$REPO/scripts/live.sh"
echo '/worktrees/' >"$REPO/.gitignore"
echo 'int main(void) { return 0; }' >"$REPO/spacesd/src/spacesd.c"
g() { git -C "$REPO" "$@"; }
commit() { g add -A && g -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "$1"; }
commit "base"

# Fake proj CLI logging todo-done calls.
cat >"$T/proj" <<EOF
#!/bin/sh
echo "\$*" >>"$T/proj.log"
EOF
chmod +x "$T/proj"

run_land() {
  out="$(cd "$REPO" && PATH="$T/bin:$PATH" PROJ="$T/proj" LAND_VM_STATE_PREFIX="$T/vmstate/devkit-kuukan" \
    CLAUDECODE=1 LIVE_ALLOW_AGENT="" LIVE_AGENTS="$T/agents" LIVE_CONFIG_DIR="$T/cfg" \
    GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.com GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.com \
    "$REPO/scripts/land.sh" "$@" 2>&1)"
}

# 1. Detached HEAD refusal gives make back hint.
g worktree add -q "$REPO/worktrees/feat1" -b feat1 main
echo '// feat1' >>"$REPO/worktrees/feat1/spacesd/src/spacesd.c"
git -C "$REPO/worktrees/feat1" add -A
git -C "$REPO/worktrees/feat1" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "feat1"

g checkout -q --detach HEAD
if run_land feat1 -m "feat1"; then fail "refuses detached HEAD"; else expect "refuses detached HEAD" 'detached' 'make -C .* back'; fi
g checkout -q main

# 2. Running agent VM for the worktree blocks land until stopped.
WT_REAL="$(cd "$REPO/worktrees/feat1" && pwd -P)"
WT_ID="$(printf %s "$WT_REAL" | shasum | cut -c1-8)"
mkdir -p "$T/vmstate/devkit-kuukan$WT_ID"
echo "$$" >"$T/vmstate/devkit-kuukan$WT_ID/app.pid"
ps -o lstart= -p "$$" | sed 's/^ *//; s/ *$//' >"$T/vmstate/devkit-kuukan$WT_ID/app.lstart"
if run_land feat1 -m "feat1"; then fail "refuses while VM running"; else expect "refuses while VM running" "wm-$WT_ID is still running" 'make -C .* stop'; fi
rm -rf "$T/vmstate/devkit-kuukan$WT_ID"

# 3. Clean land with multi-paragraph -m flags preserves commit body, closes todo, and runs live deploy automatically.
run_land feat1 -m "spacesd: feat1 subject" -m "Detailed root-cause body paragraph." --todo abcd
expect "land: multi-paragraph -m + auto deploy" 'landed feat1 on main' 'removed worktrees/feat1' '\+ make -C .*/spacesd bin/spacesd DEPLOY=1' '\+ launchctl kickstart' '!next \(user\):'
[[ "$(cat "$REPO/.git/live-commit" 2>/dev/null || true)" == "$(g rev-parse main)" ]] && ok "land: deploy recorded main" || fail "land: deploy did not record main"
[[ ! -e "$REPO/.git/land.lock" ]] && ok "land: released lock after deploy" || fail "land: left land.lock behind"
body="$(g log -1 --format='%B')"
grep -q 'Detailed root-cause body paragraph.' <<<"$body" && ok "land: preserved commit body" || fail "land: body lost ($body)"
grep -qx 'todo done abcd' "$T/proj.log" && ok "land: closed --todo abcd" || fail "land: did not close todo"

# 4. Un-rebased branch is refused when main has moved ahead.
g worktree add -q "$REPO/worktrees/stale" -b stale main~1
echo '// stale' >>"$REPO/worktrees/stale/spacesd/src/spacesd.c"
git -C "$REPO/worktrees/stale" add -A
git -C "$REPO/worktrees/stale" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "stale"
if run_land stale -m "stale"; then fail "refuses un-rebased branch"; else expect "refuses un-rebased branch" 'main has moved'; fi
g worktree remove --force "$REPO/worktrees/stale"
g branch -q -D stale

# 5. -F message file form and --no-deploy work cleanly.
prev_live="$(cat "$REPO/.git/live-commit")"
g worktree add -q "$REPO/worktrees/fix/nested" -b fix/nested main
echo '// nested' >>"$REPO/worktrees/fix/nested/spacesd/src/spacesd.c"
git -C "$REPO/worktrees/fix/nested" add -A
git -C "$REPO/worktrees/fix/nested" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "nested"
printf 'spacesd: nested fix\n\nBody from file.\n' >"$T/msg.txt"
run_land fix/nested -F "$T/msg.txt" --no-deploy
expect "land: -F file, --no-deploy, and slashed branch cleanup" 'landed fix/nested on main' 'removed worktrees/fix/nested' 'deploy deferred with --no-deploy' '!\+ make -C'
[[ "$(cat "$REPO/.git/live-commit")" == "$prev_live" ]] && ok "land: --no-deploy left live-commit untouched" || fail "land: --no-deploy modified live-commit"
[[ ! -d "$REPO/worktrees/fix" ]] && ok "land: pruned empty slashed parent dir" || fail "land: left empty parent dir"

# 6. A deploy failure after landing fails clearly while keeping the landed commit and releasing the lock.
g worktree add -q "$REPO/worktrees/faildeploy" -b faildeploy main
echo '// faildeploy' >>"$REPO/worktrees/faildeploy/spacesd/src/spacesd.c"
git -C "$REPO/worktrees/faildeploy" add -A
git -C "$REPO/worktrees/faildeploy" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "faildeploy"
if FAIL="make" run_land faildeploy -m "spacesd: faildeploy"; then
  fail "land: failed deploy must exit non-zero"
else
  expect "land: failed deploy reports recovery command" 'landed faildeploy on main' 'but deploy failed; fix that and run: make -C .* deploy'
fi
[[ ! -e "$REPO/.git/land.lock" ]] && ok "land: failed deploy released lock" || fail "land: failed deploy left land.lock behind"

exit "$bad"
