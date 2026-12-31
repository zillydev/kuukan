#!/usr/bin/env bash
# scripts/live.sh on a throwaway repo, with stand-ins for the commands that touch the desktop, and the
# spacesd makefile's refusal to build the binary launchd runs.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }
# expect NAME PATTERN... : every pattern is in $out, and a pattern starting with ! is not.
expect() {
  local name=$1 p miss=""
  shift
  for p in "$@"; do
    if [[ "$p" == !* ]]; then ! grep -qE -- "${p#!}" <<<"$out" || miss+=" has:${p#!}"; else grep -qE -- "$p" <<<"$out" || miss+=" lacks:$p"; fi
  done
  if [[ -z "$miss" ]]; then ok "$name"; else fail "$name ($miss)"$'\n'"$out"; fi
}
# Stand-ins for the commands that would touch the desktop: each logs its call and fails when named by FAIL.
mkdir -p "$T/bin" "$T/agents" "$T/cfg"
for c in make launchctl yabai sketchybar skhd; do printf '#!/bin/sh\necho "$0 $*" >>"%s/ran"\n[ "$(basename "$0")" != "${FAIL:-}" ]\n' "$T" >"$T/bin/$c"; chmod +x "$T/bin/$c"; done
real() { out="$(PATH="$T/bin:$PATH" LIVE_MAIN="$T/repo" LIVE_ALLOW_AGENT=1 LIVE_AGENTS="$T/agents" LIVE_CONFIG_DIR="$T/cfg" "$ROOT/scripts/live.sh" "$@" 2>&1)"; }
live() { out="$(LIVE_MAIN="$T/repo" LIVE_DRY=1 LIVE_AGENTS="$T/agents" LIVE_CONFIG_DIR="$T/cfg" "$ROOT/scripts/live.sh" "$@" 2>&1)"; }
g() { git -C "$T/repo" "$@"; }
commit() { g add -A && g -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m "$1"; }

mkdir -p "$T/repo"/{sketchybar/plugins,yabai,skhd,spacesd/src,spacesd/launchd,tools/spacelink,docs}
git -C "$T" init -q -b main repo
for f in sketchybar/sketchybarrc sketchybar/plugins/appearance.swift yabai/yabairc skhd/skhdrc \
  spacesd/src/spacesd.c tools/spacelink/main.swift docs/notes.md; do echo one >"$T/repo/$f"; done
echo '<string>@SPACESD_BIN@</string>' >"$T/repo/spacesd/launchd/dev.zilly.spacesd.plist.in"
echo /worktrees/ >"$T/repo/.gitignore"
commit base
branch() { # name, files it changes
  local name=$1 f
  shift
  g checkout -q -b "$name" main
  for f in "$@"; do echo "$name" >>"$T/repo/$f"; done
  commit "$name"
  g checkout -q main
}
branch bar sketchybar/sketchybarrc
branch daemon spacesd/src/spacesd.c
branch helper sketchybar/plugins/appearance.swift
branch wm yabai/yabairc skhd/skhdrc
branch plist spacesd/launchd/dev.zilly.spacesd.plist.in
branch docs docs/notes.md
branch link tools/spacelink/main.swift
# A branch that is checked out in a worktree, as every feature branch is.
g worktree add -q "$T/repo/worktrees/held" -b held main
echo held >"$T/repo/worktrees/held/sketchybar/sketchybarrc"
git -C "$T/repo/worktrees/held" add -A
git -C "$T/repo/worktrees/held" -c user.name=t -c user.email=t@example.com commit -q --no-gpg-sign -m held

live try held
expect "dry try: lists the steps" 'would: sketchybar --reload' '!launchctl' '!yabai'
[[ "$(g branch --show-current)" == main && ! -e "$T/repo/.git/live-commit" ]] && ok "dry try: leaves the checkout alone" || fail "dry try: leaves the checkout alone"
real try held
expect "try: a branch a worktree holds" 'sketchybar --reload' 'Return with: make -C .* back'
[[ "$(g rev-parse HEAD)" == "$(g rev-parse held)" && -z "$(g branch --show-current)" ]] && ok "try: detached at the branch" || fail "try: detached at the branch"
live back
expect "dry back: reloads the bar again" 'would: sketchybar --reload'
real back
expect "back: on main" 'back on main'
[[ "$(g branch --show-current)" == main ]] && ok "back: the checkout is on main" || fail "back: the checkout is on main"
rm -f "$T/repo/.git/live-commit"

live try daemon
expect "try: daemon source" 'would: make -C .*/spacesd bin/spacesd DEPLOY=1' 'would: launchctl kickstart -k gui/[0-9]+/dev.zilly.spacesd' '!sketchybar --reload'
live try helper
expect "try: a plugin helper" 'would: make -C .*/repo build' 'would: sketchybar --reload'
live try wm
expect "try: yabairc and skhdrc" 'would: yabai --restart-service' 'would: skhd --reload' '!sketchybar'
live try link
expect "try: SpaceLink" 'would: make -C .*/repo spacelink' '!make -C .*/repo build' '!sketchybar' '!yabai' '!launchctl'
live try plist
expect "try: the launchd plist" 'would: render .*dev.zilly.spacesd.plist.in' 'would: launchctl bootout' 'would: launchctl bootstrap gui/[0-9]+ ' '!kickstart'
real try plist
grep -q "<string>$T/repo/spacesd/bin/spacesd</string>" "$T/agents/dev.zilly.spacesd.plist" \
  && ok "plist: @SPACESD_BIN@ rendered to checkout path" || fail "plist: @SPACESD_BIN@ not rendered"
real back
# A symlinked plist (e.g. managed by dotfiles) must never be overwritten through the symlink.
echo 'managed-by-dotfiles' >"$T/managed.plist"
ln -sfn "$T/managed.plist" "$T/agents/dev.zilly.spacesd.plist"
real try plist
expect "plist: preserves externally managed symlink" 'keeping externally managed plist symlink' 'launchctl bootstrap'
[[ -L "$T/agents/dev.zilly.spacesd.plist" && "$(cat "$T/managed.plist")" == "managed-by-dotfiles" ]] \
  && ok "plist: symlink and target untouched" || fail "plist: symlink or target was clobbered"
real back
rm -f "$T/agents/dev.zilly.spacesd.plist" "$T/managed.plist"
rm -f "$T/repo/.git/live-commit"
live try docs
expect "try: nothing the desktop runs" 'nothing on the desktop changes' '!would:'

live deploy
expect "deploy: no record of the last one applies everything" 'would: make -C .*/repo build' 'would: make -C .*/repo spacelink' 'would: make -C .*/spacesd bin/spacesd' 'would: yabai --restart-service' 'would: sketchybar --reload'
g rev-parse HEAD >"$T/repo/.git/live-commit"
g -c user.name=t -c user.email=t@example.com merge -q --no-gpg-sign --squash daemon >/dev/null 2>&1 && commit "merge daemon"
live deploy
expect "deploy: after a merge, only what it changed" 'would: make -C .*/spacesd bin/spacesd DEPLOY=1' 'would: launchctl kickstart' '!yabai' '!sketchybar --reload'

echo dirty >>"$T/repo/yabai/yabairc"
if live try bar; then fail "try: refuses a dirty live checkout"; else expect "try: refuses a dirty live checkout" 'uncommitted changes'; fi
g checkout -q -- yabai/yabairc
if live try nope; then fail "try: unknown branch"; else expect "try: unknown branch" 'no branch or commit nope'; fi
if live try; then fail "try: needs a branch"; else expect "try: needs a branch" 'usage: make -C'; fi

# A step that fails stops the rest, and back undoes what ran.
g branch -q both main && g checkout -q both && echo both >"$T/repo/spacesd/src/spacesd.c" && echo both >"$T/repo/sketchybar/sketchybarrc" && commit both && g checkout -q main
rm -f "$T/repo/.git/live-commit"
if FAIL="make" real try both; then fail "try: a failed build stops"; else expect "try: a failed build stops" 'applying heads/[a-z_]+ failed' 'make -C .* back' '!kickstart' '!sketchybar --reload'; fi
# Until one run finishes, every run applies all that differs from the last full one and from each half-applied one.
try_steps=('make -C .*/spacesd bin/spacesd DEPLOY=1' 'launchctl kickstart' 'sketchybar --reload' '!nothing on the desktop changes')
live try both
expect "dry try: after a failed one, lists its steps again" 'would: make -C .*/spacesd bin/spacesd DEPLOY=1' 'would: sketchybar --reload'
real try both
expect "try: again after a failed one, applies all of it" "${try_steps[@]}"
real try both
expect "try: again after one that worked, applies nothing" 'nothing on the desktop changes'
if FAIL="make" real back; then fail "back: a failed build stops"; else expect "back: a failed build stops" 'applying heads/[a-z_]+ failed'; fi
real back
expect "back: again after a failed one, applies all of it" "${try_steps[@]}"
# The next run uses the checkout's live.sh, so a failed run leaves the version that wrote the record checked out.
mkdir -p "$T/repo/scripts" && g checkout -q -b newer both && cp "$ROOT/scripts/live.sh" "$ROOT/scripts/check-skhd-link.sh" "$T/repo/scripts/" && commit newer && g checkout -q main
real try newer
if FAIL="sketchybar" real back; then fail "back: a failed reload stops"; else expect "back: a failed reload stops" 'applying .*main failed' 'the checkout is back on [0-9a-f]{40}'; fi
[[ "$(g rev-parse HEAD)" == "$(g rev-parse newer)" && ! -e "$T/repo/.git/land.lock" ]] && ok "back: a failed one keeps the newer live.sh checked out" || fail "back: a failed one left $(g log -1 --format=%s) checked out"
out="$(PATH="$T/bin:$PATH" LIVE_MAIN="$T/repo" LIVE_ALLOW_AGENT=1 LIVE_AGENTS="$T/agents" LIVE_CONFIG_DIR="$T/cfg" "$T/repo/scripts/live.sh" back 2>&1)"
expect "back: again to a commit with another live.sh, applies all of it" "${try_steps[@]}" 'back on main'
[[ "$(g branch --show-current)" == main && "$(cat "$T/repo/.git/live-commit")" == "$(g rev-parse main)" ]] && ok "back: again ends on main" || fail "back: again ends on main"
g branch -q before main && g -c user.name=t -c user.email=t@example.com merge -q --no-gpg-sign --squash both >/dev/null 2>&1 && commit "merge both"
if FAIL="sketchybar" real deploy; then fail "deploy: a failed reload stops"; else expect "deploy: a failed reload stops" 'applying main failed'; fi
real deploy
expect "deploy: again after a failed one, applies all of it" "${try_steps[@]}"
g reset -q --hard before
# A half-applied commit git has since dropped leaves the desktop unknown, so everything is applied.
printf '%s\n%s\n' "$(g rev-parse main)" 1111111111111111111111111111111111111111 >"$T/repo/.git/live-commit"
real back
expect "back: from an unknown commit, applies everything" 'make -C .*/repo build' 'make -C .*/repo spacelink' 'launchctl bootstrap' 'yabai --restart-service' 'sketchybar --reload' 'skhd --reload'
rm -f "$T/repo/.git/live-commit"
if FAIL="make" real deploy; then fail "deploy: a failed first one stops"; fi
real back
expect "back: after a failed first deploy, applies everything" 'make -C .*/spacesd bin/spacesd DEPLOY=1' 'skhd --reload'
rm -f "$T/repo/.git/live-commit"
if FAIL="make" real try both; then fail "try: a failed build stops"; fi
# Agent-shell guard refuses real try/back mutations, allows LIVE_DRY=1 previews, and allows deploy on main.
rc=0
out="$(CLAUDECODE=1 LIVE_ALLOW_AGENT="" LIVE_DRY="" LIVE_MAIN="$T/repo" "$ROOT/scripts/live.sh" try both 2>&1)" || rc=$?
[[ "$rc" -eq 4 ]] && expect "agent guard: refuses real try (exit 4)" 'refusing to modify the live desktop' 'LIVE_DRY=1' || fail "agent guard: expected exit 4 for try, got $rc ($out)"
rc=0
out="$(CLAUDECODE=1 LIVE_ALLOW_AGENT="" LIVE_DRY="" LIVE_MAIN="$T/repo" "$ROOT/scripts/live.sh" back 2>&1)" || rc=$?
[[ "$rc" -eq 4 ]] && expect "agent guard: refuses real back (exit 4)" 'refusing to modify the live desktop' 'LIVE_DRY=1' || fail "agent guard: expected exit 4 for back, got $rc ($out)"
out="$(CLAUDECODE=1 LIVE_ALLOW_AGENT="" LIVE_DRY=1 LIVE_MAIN="$T/repo" "$ROOT/scripts/live.sh" back 2>&1)"
expect "agent guard: allows LIVE_DRY=1 preview" 'would:'
# deploy refuses when the main checkout is still detached from a try.
if live deploy; then fail "deploy: refuses detached HEAD"; else expect "deploy: refuses detached HEAD" 'not on main' 'make -C .* back'; fi
# live.sh shares land.lock and refuses when another live/land process holds it.
mkdir "$T/repo/.git/land.lock"
echo "$$ test" >"$T/repo/.git/land.lock/holder"
ps -o lstart= -p "$$" | sed 's/^ *//; s/ *$//' >"$T/repo/.git/land.lock/lstart"
if real back; then fail "lock: refuses while land.lock is held"; else expect "lock: refuses while land.lock is held" 'another land or live command holds'; fi
rm -rf "$T/repo/.git/land.lock"
: >"$T/ran"
real back
out="$(cat "$T/ran")"
expect "back: after a failed try, undoes the whole branch" 'make -C .*/spacesd bin/spacesd DEPLOY=1' 'launchctl kickstart' 'sketchybar --reload'
# On main, an agent shell can run deploy directly without LIVE_ALLOW_AGENT.
rm -f "$T/repo/.git/live-commit"
out="$(PATH="$T/bin:$PATH" CLAUDECODE=1 ANTIGRAVITY_AGENT=1 LIVE_ALLOW_AGENT="" LIVE_DRY="" LIVE_MAIN="$T/repo" LIVE_AGENTS="$T/agents" LIVE_CONFIG_DIR="$T/cfg" "$ROOT/scripts/live.sh" deploy 2>&1)"
expect "agent guard: allows real deploy on main" 'make -C .*/spacesd bin/spacesd DEPLOY=1' 'launchctl bootstrap' '!refusing to modify'
[[ "$(cat "$T/repo/.git/live-commit")" == "$(g rev-parse main)" ]] && ok "agent guard: deploy recorded main" || fail "agent guard: deploy did not record main"
real try docs
real back
[[ "$(cat "$T/repo/.git/live-commit")" == "$(g rev-parse main)" ]] && ok "the record follows the checkout" || fail "the record follows the checkout"

# After restarting spacesd, live.sh checks `spacesd -m status` and warns on ax=0.
branch daemon_ax spacesd/src/spacesd.c
mkdir -p "$T/repo/spacesd/bin"
cat >"$T/repo/spacesd/bin/spacesd" <<'EOF'
#!/bin/sh
echo "displays=1 spaces=2 windows=0 ccm=0 gen=1 shadow=0 ax=${FAKE_AX:-1}"
EOF
chmod +x "$T/repo/spacesd/bin/spacesd"
rm -f "$T/repo/.git/live-commit"
FAKE_AX=0 real try daemon_ax
expect "try: daemon warns when ax=0" 'WARNING: spacesd does not have Accessibility' 'spacesd -m axprompt' 'Device Control and Data Access'
FAKE_AX=1 real back
expect "back: daemon quiet when ax=1" 'launchctl kickstart' '!WARNING: spacesd does not have Accessibility'
printf '#!/bin/sh\necho "spacesd not running" >&2\nexit 1\n' >"$T/repo/spacesd/bin/spacesd"
if LIVE_STATUS_WAIT=1 real try daemon_ax; then fail "try: a daemon that never comes up fails"; else expect "try: a daemon that never comes up fails" 'spacesd does not answer after its restart' '/tmp/spacesd.err.log' 'applying heads/[a-z_]+ failed'; fi
rm "$T/repo/spacesd/bin/spacesd"
real back
rm -rf "$T/repo/spacesd/bin"

# Named as the live binary, this checkout's spacesd must refuse to build without DEPLOY=1.
if out="$(make -C "$ROOT/spacesd" -B bin/spacesd LIVE_BIN="$ROOT/spacesd/bin/spacesd" 2>&1)"; then
  fail "makefile: built the live binary without DEPLOY=1"
else
  expect "makefile: refuses the live binary without DEPLOY=1" 'launchd runs' '!clang'
fi

# With DEPLOY=1 and no spacesd-selfsign cert, the makefile must refuse an ad-hoc deploy build.
if out="$(make -C "$ROOT/spacesd" -B bin/spacesd DEPLOY=1 SIGN_ID= 2>&1)"; then
  fail "makefile: built an ad-hoc deploy binary without spacesd-selfsign"
else
  expect "makefile: refuses ad-hoc deploy without spacesd-selfsign" 'spacesd-selfsign cert is missing' 'setup-codesign\.sh' '!clang'
fi

# live.sh rebuilds for a changed makefile, so the binary must depend on it. -W treats a file as just changed.
mkdir -p "$T/daemon/bin"
cp -R "$ROOT/spacesd/makefile" "$ROOT/spacesd/src" "$ROOT/spacesd/vendor" "$T/daemon"
touch "$T/daemon/bin/spacesd"
out="$(make -C "$T/daemon" -n bin/spacesd 2>&1)"
expect "makefile: an unchanged daemon is up to date" '!clang'
out="$(make -C "$T/daemon" -n -W makefile bin/spacesd 2>&1)"
expect "makefile: a changed makefile rebuilds the daemon" 'clang'
mkdir "$T/unsigned"
printf '#!/bin/sh\nexit 0\n' >"$T/unsigned/clang"
printf '#!/bin/sh\nexit 1\n' >"$T/unsigned/codesign"
chmod +x "$T/unsigned/clang" "$T/unsigned/codesign"
echo signed >"$T/daemon/bin/spacesd"
if PATH="$T/unsigned:$PATH" make -C "$T/daemon" -B bin/spacesd SIGN_ID=x >/dev/null 2>&1 || [[ "$(cat "$T/daemon/bin/spacesd")" != signed ]]; then
  fail "makefile: a failed signing keeps the old daemon"
else
  ok "makefile: a failed signing keeps the old daemon"
fi

exit $bad
