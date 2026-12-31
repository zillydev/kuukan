#!/usr/bin/env bash
# The keep-awake item left of the notch: click toggle, live config, Theater mode and a stopped daemon, against a real
# okiro daemon in the guest that only pretends to run pmset. OKIRO_BIN names the host build to test.
set -euo pipefail

# A relative OKIRO_BIN is relative to the caller's directory, so it is resolved before the cd.
if [[ -n "${OKIRO_BIN:-}" ]]; then
  [[ -f "$OKIRO_BIN" && -x "$OKIRO_BIN" ]] || { echo "OKIRO_BIN=$OKIRO_BIN is not an executable okiro build"; exit 1; }
  [[ "$OKIRO_BIN" == /* ]] || OKIRO_BIN="$PWD/$OKIRO_BIN"
fi
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

okiro_bin=""
for f in "${OKIRO_BIN:-}" "$PWD/../../scratch/okiro/bin/okiro" "$HOME/.local/bin/okiro" "$(command -v okiro || true)"; do
  if [[ -f "$f" && -x "$f" ]]; then okiro_bin="$f"; break; fi
done
[[ -n "$okiro_bin" ]] || { echo "no okiro build on this host: run make build in its checkout, or set OKIRO_BIN"; exit 1; }
echo "okiro build under test: $okiro_bin"

share="$(scripts/agent-app.sh paths | tr ' ' '\n' | sed -n 's/^share=//p')"
OKIRO='$HOME/.local/bin/okiro'
STATUS=/tmp/okiro-proof-status.json
STOP='pkill -x okiro; while pgrep -x okiro >/dev/null; do :; done'
theater=""
cleanup() {
  local rc=$?
  trap - EXIT
  [[ -z "$theater" ]] || scripts/ui key shift+alt+f || true
  scripts/ui run "$STOP; rm -rf /tmp/okiro-proof* ~/.local/bin/okiro" || true
  rm -f "$share/okiro-proof-bin"
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 143' TERM

fail() { echo "$1: $(scripts/ui bar --query okiro | jq -c '{drawing: .geometry.drawing, icon: .icon.value, color: .icon.color, label: .label.value, label_drawing: .label.drawing, popup}')"; exit 1; }
item() { scripts/ui until "sketchybar --query $1 | jq -e '$2'" >/dev/null || fail "$1 is not $2"; }
status() { scripts/ui until "jq -e '$1' $STATUS" >/dev/null || { scripts/ui run "cat $STATUS"; fail "okiro status is not $1"; }; }
remaining() { scripts/ui run "jq .remaining_secs $STATUS"; }
# looks ICON COLOR: an icon and nothing else. The bar reports a popup only for an item that has popup rows.
looks() {
  item okiro ".icon.value == \"$1\" and .icon.color == \"$2\" and .label.drawing == \"off\" and .label.value == \"\" and (has(\"popup\") | not)"
}
idle() { looks 󰒲 0xffa6adc8; }
awake() { looks 󰅶 0xfff9e2af; }
# same_size STATE: okiro, theme and their pills measure the same with either theme glyph.
same_size() {
  local sizes
  sizes="$(scripts/ui run 'was="$(sketchybar --query theme | jq -r .icon.value)"
    for glyph in 󰖔 󰖙 "$was"; do
      sketchybar --set theme icon="$glyph"
      for i in theme theme_bracket okiro okiro_bracket; do
        sketchybar --query $i | jq -r --arg i "$i" --arg g "$glyph" "\"\(\$g) \(\$i) \(.bounding_rects | to_entries[0].value.size | map(round) | join(\"x\"))\""
      done
    done')"
  [[ "$(awk '{ print $3 }' <<<"$sizes" | sort -u)" == 32x39 && "$(wc -l <<<"$sizes")" -eq 12 ]] || { printf '%s\n' "$1: the buttons differ in size:" "$sizes"; exit 1; }
  echo "ok $1: okiro, theme and their brackets are all 32x39"
}
# click click|rclick: the pointer leaves the top edge afterwards, where it would call up the menu bar.
click() {
  local at
  at="$(scripts/ui bar --query okiro | jq -r '.bounding_rects | to_entries[0].value | "\(.origin[0] + .size[0] / 2 | round) \(.origin[1] + .size[1] / 2 | round)"')"
  scripts/ui "$1" ${at% *} ${at#* }
  scripts/ui move 512 500
}
config() { scripts/ui run "cfg=/tmp/okiro-proof-config/config.json; printf '%s' '$1' >\"\$cfg.tmp\" && mv \"\$cfg.tmp\" \"\$cfg\""; }
start_daemon() {
  # A killed daemon leaves its last snapshot behind.
  scripts/ui run "rm -f $STATUS; OKIRO_CONFIG=/tmp/okiro-proof-config/config.json OKIRO_STATUS_FILE=$STATUS OKIRO_LID_FILE=/tmp/okiro-proof-lid OKIRO_SOUND_LOG=/tmp/okiro-proof-sound.log OKIRO_DRY_PMSET=1 OKIRO_NO_SOUND=1 nohup $OKIRO >>/tmp/okiro-proof.log 2>&1 &"
  status '.state == "idle"'
}
# holds NAME OTHER: the daemon and macOS agree that it holds the assertion NAME and not OTHER.
holds() {
  status "(.assertions | index(\"$1\")) and (.assertions | index(\"$2\") | not)"
  scripts/ui until "held=\"\$(pmset -g assertions | grep '(okiro)')\"; grep -q '$1' <<<\"\$held\" && ! grep -q '$2' <<<\"\$held\"" || fail "macOS does not hold $1 alone"
}

cp "$okiro_bin" "$share/okiro-proof-bin"
# The wrapper gives the bar's clicks the daemon's socket; the binary keeps the name okiro for pkill.
scripts/ui run 'mkdir -p ~/.local/bin /tmp/okiro-proof-bin /tmp/okiro-proof-config && echo open >/tmp/okiro-proof-lid &&
  install -m 755 "/Volumes/My Shared Files/agent/okiro-proof-bin" /tmp/okiro-proof-bin/okiro &&
  printf "#!/bin/sh\nexport OKIRO_SOCKET=/tmp/okiro-proof.sock\nexec /tmp/okiro-proof-bin/okiro \"\$@\"\n" >~/.local/bin/okiro &&
  chmod +x ~/.local/bin/okiro'
start_daemon

order="$(for i in todo.work todo.personal okiro theme; do scripts/ui bar --query "$i" | jq -r --arg i "$i" '"\(.bounding_rects | to_entries[0].value.origin[0]) \($i)"'; done | sort -n | awk '{ print $2 }' | paste -sd' ' -)"
[[ "$order" == "todo.work todo.personal okiro theme" ]] || { echo "left of the notch the order is: $order"; exit 1; }
scripts/ui bar --query bar | jq -e '.items | map(select(startswith("okiro."))) | length == 0' >/dev/null || { echo "okiro has popup items"; exit 1; }
scripts/ui move 512 500
idle
same_size idle
scripts/ui snap --bar okiro-1-idle
echo "ok okiro sits between the todos and the theme, idle and without a popup"

click click
status '.state == "active_indefinite"'
awake
same_size active
scripts/ui snap --bar okiro-2-active
click click
status '.state == "idle"'
idle
click rclick
status '.state == "active_indefinite"'
awake
click rclick
status '.state == "idle"'
idle
echo "ok a left or right click starts and ends an indefinite session"

config '{"default_duration":"1h","allow_display_sleep":false}'
status '.config.default_duration == "1h" and .config.allow_display_sleep == false and .config_error == null'
click click
status '.state == "active_timed" and .remaining_secs > 3500'
holds PreventUserIdleDisplaySleep PreventUserIdleSystemSleep
awake
same_size "timed session"
# A session that started over would show more time left than this.
status '.remaining_secs <= 3598'
before="$(remaining)"
config '{"default_duration":"1h","allow_display_sleep":true}'
status ".config.allow_display_sleep == true and .config_error == null and .state == \"active_timed\" and .remaining_secs <= $before and .remaining_secs > 3400"
holds PreventUserIdleSystemSleep PreventUserIdleDisplaySleep
for bad in '{"unknown_key":true}' '{"default_duration":'; do
  config "$bad"
  status ".config_error != null and .config.default_duration == \"1h\" and .config.allow_display_sleep == true and .state == \"active_timed\" and .remaining_secs <= $before"
  config '{"default_duration":"1h"}'
  status '.config_error == null and .state == "active_timed"'
done
awake
echo "ok a saved config applies to the running session, and an invalid one is reported and ignored"

scripts/ui key shift+alt+f
theater=1
hidden() {
  for i in okiro okiro_bracket; do item "$i" '.geometry.drawing == "off"'; done
}
hidden
status ".remaining_secs <= $(remaining) - 2"
hidden
# Only a push from the daemon replaces this colour.
scripts/ui run "sketchybar --set okiro icon.color=0xffffffff; $OKIRO --bar-sync"
awake
hidden
scripts/ui snap --bar okiro-3-theater
scripts/ui key shift+alt+f
theater=""
for i in okiro okiro_bracket; do item "$i" '.geometry.drawing == "on"'; done
status '.state == "active_timed"'
awake
same_size "after Theater mode"
echo "ok Theater mode keeps okiro hidden while the daemon updates it, and brings it back"

scripts/ui run "$STOP"
idle
same_size offline
click click
scripts/ui until 'test -z "$(pgrep -f "plugins/okiro.s[h]")"' || fail "the click hangs without a daemon"
idle
scripts/ui run 'NAME=okiro SENDER=mouse.clicked BUTTON=left ~/.config/sketchybar/plugins/okiro.sh ~/.local/bin/okiro 0xffa6adc8' || fail "the click fails without a daemon"
start_daemon
click click
status '.state == "active_timed"'
awake
# A killed daemon cannot reset the icon, so the click has to.
scripts/ui run 'pkill -KILL -x okiro; while pgrep -x okiro >/dev/null; do :; done'
awake
click click
idle
start_daemon
scripts/ui run "sketchybar --set okiro icon.color=0xffffffff; $OKIRO --bar-sync"
idle
click click
status '.state == "active_timed"'
awake
echo "ok without the daemon the icon is idle and clicks do nothing, and a new daemon brings the toggle back"
