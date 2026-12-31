#!/usr/bin/env bash
# scripts/check-skhd-link.sh against throwaway home folders, and that `make apply` and live.sh stop on it.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }

# home NAME: a home whose rendered skhdrc exists; the caller then lays out ~/.config/skhd.
home() {
  H="$T/$1"
  mkdir -p "$H/.config/kuukan" "$H/checkout/skhd"
  echo rendered >"$H/.config/kuukan/skhdrc"
  echo default >"$H/checkout/skhd/skhdrc"
}
check() { rc=0; out="$(HOME="$H" "$ROOT/scripts/check-skhd-link.sh" "$H/.config/kuukan/skhdrc" 2>&1)" || rc=$?; }
accepts() {
  check
  if [[ "$rc" -eq 0 && -z "$out" ]]; then ok "$1"; else fail "$1 (exit $rc: $out)"; fi
}
refuses() { # name, what the message says is wrong, the fix it names
  check
  if [[ "$rc" -eq 1 ]] && grep -qF "$2" <<<"$out" && grep -qF "to fix it, $3" <<<"$out"; then ok "$1"; else fail "$1 (exit $rc: $out)"; fi
}

home linked
mkdir "$H/.config/skhd"
ln -s "$H/.config/kuukan/skhdrc" "$H/.config/skhd/skhdrc"
accepts "accepts the link make install makes"
rm "$H/.config/kuukan/skhdrc"
accepts "accepts that link before the first render"
echo rendered >"$H/.config/kuukan/skhdrc"

# The first two are what make install repairs by itself; it refuses to replace the rest.
home none
refuses "refuses a missing skhdrc" "does not exist" "run: make -C $ROOT install"

home migrate
ln -s "$ROOT/skhd" "$H/.config/skhd"
refuses "refuses ~/.config/skhd linked to the checkout's skhd/" "resolves to $ROOT/skhd/skhdrc" "run: make -C $ROOT install"

home folder
ln -s "$H/checkout/skhd" "$H/.config/skhd"
refuses "refuses ~/.config/skhd linked elsewhere" "/folder/checkout/skhd/skhdrc" "move $H/.config/skhd aside, then run: make -C $ROOT install"

home file
mkdir "$H/.config/skhd"
echo own >"$H/.config/skhd/skhdrc"
refuses "refuses a skhdrc that is a plain file" "/file/.config/skhd/skhdrc" "move $H/.config/skhd/skhdrc aside, then run: make -C $ROOT install"

home broken
mkdir "$H/.config/skhd"
ln -s "$H/gone" "$H/.config/skhd/skhdrc"
refuses "refuses a broken link" "is a broken link" "move $H/.config/skhd/skhdrc aside, then run: make -C $ROOT install"

# -n prints the recipe without running it, so no service restarts here. The whole line is matched, so nothing on it
# can swallow the failure.
steps="$(make -C "$ROOT" -n apply | grep -oE '^scripts/check-skhd-link\.sh "\$HOME/\.config/kuukan/skhdrc"$|^(yabai --restart-service|sketchybar --reload|skhd --reload)' | cut -d' ' -f1 | paste -sd' ' -)"
[[ "$steps" == "scripts/check-skhd-link.sh yabai sketchybar skhd" ]] && ok "make apply checks before it restarts anything" || fail "make apply order: $steps"

# live.sh on a throwaway checkout, with stand-ins for skhd and yabai that record each call.
R="$T/repo"
mkdir -p "$R/scripts" "$R/skhd" "$R/yabai" "$R/spacesd/scripts" "$T/bin"
cp "$ROOT/scripts/render-skhdrc.sh" "$ROOT/scripts/check-skhd-link.sh" "$R/scripts/"
cp "$ROOT/spacesd/scripts/merged-config.sh" "$R/spacesd/scripts/"
cp "$ROOT/config.default.json" "$R/"
echo one | tee "$R/skhd/skhdrc" >"$R/yabai/yabairc"
for c in skhd yabai; do printf '#!/bin/sh\necho "$(basename "$0") $*" >>"%s/ran"\n' "$T" >"$T/bin/$c"; chmod +x "$T/bin/$c"; done
g() { git -C "$R" -c user.name=t -c user.email=t@example.com "$@"; }
git init -q -b main "$R"
g add -A && g commit -q --no-gpg-sign -m base
base="$(g rev-parse HEAD)"
hotkeys() { echo "$1" >"$R/skhd/skhdrc"; echo "$1" >"$R/yabai/yabairc"; g add -A; g commit -q --no-gpg-sign -m "$1"; }
g checkout -q -b feat && hotkeys feat && g checkout -q main && hotkeys main
# live HOME_NAME COMMAND...: runs live.sh with the desktop recorded at base.
live() {
  H="$T/$1"
  shift
  echo "$base" >"$R/.git/live-commit"
  rm -f "$T/ran"
  rc=0
  out="$(HOME="$H" PATH="$T/bin:$PATH" LIVE_MAIN="$R" LIVE_ALLOW_AGENT=1 LIVE_DRY="${DRY:-}" LIVE_AGENTS="$T/agents" LIVE_CONFIG_DIR="$H/.config/kuukan" "$ROOT/scripts/live.sh" "$@" 2>&1)" || rc=$?
}
stops() { # name
  if [[ "$rc" -ne 0 && ! -e "$T/ran" && "$(cat "$R/.git/live-commit")" == "$base" && "$(g branch --show-current)" == "$at" ]] \
    && grep -qF "make -C $R install" <<<"$out"; then ok "$1"; else fail "$1 (exit $rc: $out)"; fi
}
at=main
live folder deploy
stops "deploy: a wrong link applies nothing"
live folder try feat
stops "try: a wrong link leaves the checkout and the record alone"
DRY=1 live folder try feat
stops "dry try: a wrong link fails the preview too"
live linked try feat
[[ "$rc" -eq 0 && "$(cat "$T/ran")" == $'yabai --restart-service\nskhd --reload' ]] && ok "try: applies with the right link" || fail "try: applies with the right link (exit $rc: $out)"
at=""
live folder back
stops "back: a wrong link leaves the checkout and the record alone"
live linked back
[[ "$rc" -eq 0 && "$(tail -1 "$T/ran")" == "skhd --reload" ]] && ok "back: reloads a linked skhd" || fail "back: reloads a linked skhd (exit $rc: $out)"

exit $bad
