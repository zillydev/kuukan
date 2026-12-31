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

# ===== script= and click_script= commands =====
# Every command the bar registers, run by /bin/sh as sketchybar does, with stand-ins that print the arguments they get.
ODD="Pat's \$HOME \`id\` \"q\" \\ \\n & ; * Tasks"
ODD_HOME="$T/Pat's home"
mkdir -p "$ODD_HOME/.config/sketchybar/plugins" "$T/log" "$T/print" "$T/Pat's bin"
cat >"$T/log/sketchybar" <<'SH'
#!/bin/sh
for arg; do case "$arg" in script=?* | click_script=?*) printf '%s\n' "${arg#*script=}" >>"$CALLS" ;; esac; done
SH
cat >"$T/print/sketchybar" <<'SH'
#!/bin/sh
printf '%s' "${0##*/}"
[ $# -eq 0 ] || printf '|%s' "$@"
echo
SH
chmod +x "$T/log/sketchybar" "$T/print/sketchybar"
for plugin in "$ROOT"/sketchybar/plugins/*.sh; do cp "$T/print/sketchybar" "$ODD_HOME/.config/sketchybar/plugins/${plugin##*/}"; done
cp "$T/print/sketchybar" "$T/Pat's bin/spacesd"
jq -n --arg odd "$ODD" '{
  bar: {font: $odd, colors: {red: "r\($odd)", blue: "b\($odd)", mauve: "m\($odd)", yellow: "y\($odd)", subtext: "s\($odd)"}},
  widgets: {
    theme: {shortcut: $odd}, okiro: {bin: "~/\($odd)/okiro"}, media: {app: $odd},
    todos: [{id: "todo.pat'"'"'s", icon: "x", file: "~/\($odd)/Todos.md"}, {id: "todo.b", icon: "x", file: "/\($odd)"}]
  },
  pinned_apps: [{id: "Odd", app: $odd, icon: "x", bar: true}]
}' >"$T/odd.json"

for shell in /bin/bash "$(command -v bash)"; do
  version="bash $("$shell" -c 'echo "${BASH_VERSION%%(*}"')"
  : >"$T/calls"
  CALLS="$T/calls" HOME="$ODD_HOME" KUUKAN_CONFIG="$T/odd.json" SPACESD="$T/Pat's bin/spacesd" PATH="$T/log:$PATH" \
    "$shell" "$ROOT/sketchybar/sketchybarrc" >/dev/null 2>"$T/err"
  : >"$T/ran"
  broken=0
  while IFS= read -r command; do
    # cat reads until a command's background part has finished too.
    if HOME="$ODD_HOME" PATH="$T/print:$PATH" /bin/sh -c "$command" 2>"$T/sh.err" | cat >>"$T/ran" && [[ ! -s "$T/sh.err" ]]; then continue; fi
    printf '  %s\n  %s\n' "$command" "$(cat "$T/sh.err")"
    broken=1
  done <"$T/calls"
  if [[ $broken == 0 && -s "$T/calls" && ! -s "$T/err" ]]; then ok "$version: sh runs every command"; else fail "$version: sh runs every command"; fi
  while IFS= read -r want; do
    if grep -qxF -- "$want" "$T/ran"; then ok "$version: ${want%%|*} gets its arguments verbatim"; else fail "$version: no command ran $want"; fi
  done <<EOT
todo.sh|$ODD_HOME/$ODD/Todos.md|45
todo.sh|/$ODD|45
volume.sh|$ODD|r$ODD|b$ODD
theme.sh|$ODD|m$ODD|y$ODD
okiro.sh|$ODD_HOME/$ODD/okiro|s$ODD
media_ctrl.sh|$ODD
wake.sh|39|200
spacesd|-m|app|$ODD
spacesd|-m|focus|22
status_detail.sh
sketchybar|--set|clock|popup.drawing=off|--set|battery|popup.drawing=off|--set|media.anchor|popup.drawing=off|--set|todo.b|popup.drawing=off|--set|todo.pat's|popup.drawing=toggle
sketchybar|--set|battery|popup.drawing=off|--set|media.anchor|popup.drawing=off|--set|todo.pat's|popup.drawing=off|--set|todo.b|popup.drawing=off|--set|clock|popup.drawing=toggle
EOT
done

exit $bad
