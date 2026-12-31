#!/usr/bin/env bash
# sketchybarrc and yabairc on throwaway user configs, with stand-ins that log the commands they would run.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }

mkdir "$T/bin" "$T/home"
for c in sketchybar yabai sudo; do
  printf '#!/bin/sh\necho "$(basename "$0") $*" >>"$CALLS"\n' >"$T/bin/$c"
  chmod +x "$T/bin/$c"
done
# calls RC CONFIG: what RC runs with CONFIG as the user config; its messages go to $T/err.
calls() {
  printf '%s' "$2" >"$T/config.json"
  : >"$T/calls"
  CALLS="$T/calls" HOME="$T/home" KUUKAN_CONFIG="$T/config.json" SPACESD=/usr/bin/true PATH="$T/bin:$PATH" \
    bash "$ROOT/$1" >/dev/null 2>"$T/err"
  cat "$T/calls"
}

for rc in sketchybar/sketchybarrc yabai/yabairc; do
  defaults="$(calls "$rc" '{}')"
  [[ "$(wc -l <<<"$defaults")" -gt 5 && ! -s "$T/err" ]] || fail "$rc: runs with the defaults"
  if [[ "$(calls "$rc" '{"bar": {"height": 50}}')" != "$defaults" ]]; then ok "$rc: a user setting applies"; else fail "$rc: a user setting applies"; fi
  taller="$(calls "$rc" '{"bar": {"height": 50}}')"
  for odd in '"widgets": {"clock": false}' '"pinned_apps": {"a": "b"}' '"hotkeys": false' '"widgets": {"todos": ["x"]}, "pinned_apps": null'; do
    got="$(calls "$rc" "{\"bar\": {\"height\": 50, \"font\": 7}, $odd}")"
    if [[ "$odd" == *'"x"'* ]]; then
      # Its own list, though empty, replaces the default one.
      [[ "$got" == *"${taller%%$'\n'*}"* ]] && grep -q 'ignoring widgets.todos.0 in' "$T/err" && ok "$rc: an unusable list entry is left out" || fail "$rc: an unusable list entry is left out"
    elif [[ "$got" == "$taller" ]] && grep -q 'ignoring bar.font in' "$T/err"; then
      ok "$rc: only the unusable values are left out of $odd"
    else
      fail "$rc: only the unusable values are left out of $odd"
    fi
  done
  nulls='{"bar": {"height": 5e1, "font": null}, "pinned_apps": null, "widgets": null, "window_manager": {"float_apps": null}, "session_status_file": null}'
  if [[ "$(calls "$rc" "$nulls")" == "$taller" && ! -s "$T/err" ]]; then ok "$rc: null stands for the default"; else fail "$rc: null stands for the default"; fi
  for height in '"60"' 0 500 39.5 '[]'; do
    if [[ "$(calls "$rc" "{\"bar\": {\"height\": $height}}")" == "$defaults" ]] && grep -q 'ignoring bar.height in' "$T/err"; then
      ok "$rc: height $height is ignored"
    else
      fail "$rc: height $height is ignored"
    fi
  done
  for broken in '{"bar": {"height": 50,}}' '["bar"]' '' '{} {}'; do
    if [[ "$(calls "$rc" "$broken")" == "$defaults" ]] && grep -q "$T/config.json is not a valid config" "$T/err"; then
      ok "$rc: '$broken' gives the defaults and says so"
    else
      fail "$rc: '$broken' gives the defaults and says so"
    fi
  done
done

exit $bad
