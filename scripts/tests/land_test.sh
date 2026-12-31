#!/usr/bin/env bash
# Offline tests for scripts/land.sh on a throwaway repo.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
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

# Fake ccm CLI logging todo-done calls (and emulating repo land in space mode).
cat >"$T/ccm" <<EOF
#!/bin/sh
set -e
printf '%s|ccm %s\n' "\$(pwd -P)" "\$*" >>"$T/ccm.log"
[ "\$1 \$2" = "repo land" ] || exit 0
repo="\${SPACE_REPO:?}"
branch=\$(git -C "worktrees/\$3" symbolic-ref --short HEAD)
if [ ! -e "\$(pwd -P).land.json" ]; then
  git -C "\$repo" merge --squash -q "\$branch" >/dev/null
  git -C "\$repo" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "\$5"
  git -C "\$repo" push -q origin main
  printf '{\n  "dir": "%s",\n  "branch": "%s"\n}' "\$3" "\$branch" >"\$(pwd -P).land.json"
fi
[ -z "\${STUB_LAND_STOPS:-}" ] || { echo "ccm stopped" >&2; exit 1; }
rm "\$(pwd -P).land.json"
git -C "\$repo" worktree remove "\$(pwd -P)/worktrees/\$3"
git -C "\$repo" branch -q -D "\$branch"
EOF
chmod +x "$T/ccm"

run_land() {
  out="$(cd "$REPO" && PATH="$T/bin:$PATH" CCM="$T/ccm" LAND_VM_STATE_PREFIX="$T/vmstate/devkit-kuukan" \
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
grep -q '|ccm todo done abcd$' "$T/ccm.log" && ok "land: closed --todo abcd via ccm" || fail "land: did not close todo"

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

# 7. Space mode (<space>/repos/<uuid-v7>): delegates squash/push/cleanup to ccm repo land, preserves multi-paragraph
#    messages, checks origin/main ancestry, retries interrupted .land.json, closes todos via ccm, and deploys.
SPACE="$T/space"
SREPO="$SPACE/repos/01a2aa7b-0000-7ccd-8e74-7003bf85c6d4"
SWORK="$SPACE/w/ws1"
SWT="$SWORK/worktrees/kuukan"
mkdir -p "$SPACE/repos" "$SWORK/worktrees"
git init -q --bare "$T/origin.git"
git init -q -b main "$SREPO"
mkdir -p "$SREPO/scripts" "$SREPO/spacesd/src"
cp "$ROOT/scripts/land.sh" "$SREPO/scripts/land.sh"
cp "$ROOT/scripts/live.sh" "$SREPO/scripts/live.sh"
chmod +x "$SREPO/scripts/land.sh" "$SREPO/scripts/live.sh"
echo 'int main(void) { return 0; }' >"$SREPO/spacesd/src/spacesd.c"
git -C "$SREPO" add -A
git -C "$SREPO" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "base"
git -C "$SREPO" remote add origin "$T/origin.git"
git -C "$SREPO" push -q origin main

run_space_land() {
  out="$(cd "$SREPO" && PATH="$T/bin:$PATH" CCM="$T/ccm" SPACE_REPO="$SREPO" LAND_VM_STATE_PREFIX="$T/vmstate/devkit-kuukan" \
    CLAUDECODE=1 LIVE_ALLOW_AGENT="" LIVE_AGENTS="$T/agents" LIVE_CONFIG_DIR="$T/cfg" \
    GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.com GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.com \
    "$SREPO/scripts/land.sh" "$@" 2>&1)"
}

git -C "$SREPO" worktree add -q -b feat/space "$SWT" main
echo '// space' >>"$SWT/spacesd/src/spacesd.c"
git -C "$SWT" add -A
git -C "$SWT" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "space change"

# Origin moved ahead on another machine -> refused before ccm repo land runs.
git clone -q -b main "$T/origin.git" "$T/other"
echo 'remote note' >"$T/other/remote.txt"
git -C "$T/other" add -A
git -C "$T/other" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "remote"
git -C "$T/other" push -q origin main
: >"$T/ccm.log"
if run_space_land feat/space -m "spacesd: space"; then
  fail "space: refuses branch behind origin/main"
else
  expect "space: refuses branch behind origin/main" 'main has moved on origin'
fi
[[ ! -s "$T/ccm.log" ]] && ok "space: refusal did not invoke ccm" || fail "space: refusal invoked ccm"

# Fast-forward main, rebase branch, test interrupted .land.json recovery + clean completion.
git -C "$SREPO" pull -q --ff-only origin main
git -C "$SWT" rebase -q main
if STUB_LAND_STOPS=1 run_space_land feat/space -m "spacesd: space subject" -m "Space body." --todo ef56; then
  fail "space: interrupted ccm repo land must fail"
else
  expect "space: interrupted land points to retry" 'origin accepted feat/space' 'run this again'
fi
: >"$T/ccm.log"
run_space_land feat/space -m "spacesd: space subject" -m "Space body." --todo ef56
expect "space: retry finishes land, closes todo, deploys" 'landed feat/space on main and origin/main' '\+ make -C .*/spacesd bin/spacesd DEPLOY=1' '!not pushed'
[[ "$(git -C "$SREPO" log -1 --format='%B')" == *"Space body."* ]] && ok "space: preserved multi-paragraph message" || fail "space: lost message body"
grep -q '|ccm todo done ef56$' "$T/ccm.log" && ok "space: closed --todo ef56 via ccm" || fail "space: did not close todo"
[[ ! -e "$SREPO/.git/land.lock" ]] && ok "space: released lock" || fail "space: left land.lock behind"

exit "$bad"
