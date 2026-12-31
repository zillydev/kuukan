#!/usr/bin/env bash
# The okiro bar item: sketchybarrc's layout for each widget combination, the plugin with stand-ins for sketchybar and
# okiro, and which build the VM proof picks.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }
# is NAME GOT WANT
is() { if [[ "$2" == "$3" ]]; then ok "$1"; else fail "$1"; printf '  got:\n%s\n  want:\n%s\n' "$2" "$3"; fi; }
# has/lacks NAME TEXT PATTERN
has() { if grep -q -- "$3" <<<"$2"; then ok "$1"; else fail "$1"; fi; }
lacks() { if grep -q -- "$3" <<<"$2"; then fail "$1"; else ok "$1"; fi; }

mkdir -p "$T/bin" "$T/home/.local/bin" "$T/home/my tools"
for c in sketchybar yabai sudo; do
  printf '#!/bin/sh\necho "$(basename "$0") $*" >>"$CALLS"\n' >"$T/bin/$c"
done
# DAEMON: up, down, or rejects (reachable, but the toggle fails).
cat >"$T/home/.local/bin/okiro" <<'SH'
#!/bin/sh
echo "okiro $*" >>"$CALLS"
case "${DAEMON:-up} $1" in
  down*) echo "okiro: cannot reach okiro daemon" >&2; exit 1 ;;
  "rejects --toggle") echo "okiro: cannot apply power settings" >&2; exit 1 ;;
esac
SH
chmod +x "$T/bin"/* "$T/home/.local/bin/okiro"
cp "$T/home/.local/bin/okiro" "$T/home/my tools/okiro"
export CALLS="$T/calls" HOME="$T/home" PATH="$T/bin:$PATH"

# ===== sketchybarrc =====
# rc CONFIG: the bar's commands with CONFIG as the user config; its messages go to $T/err.
rc() {
  printf '%s' "$1" >"$T/config.json"
  : >"$CALLS"
  # Descriptor 9 keeps the substitution open until the background sync has finished too.
  : "$(KUUKAN_CONFIG="$T/config.json" SPACESD=/usr/bin/true bash "$ROOT/sketchybar/sketchybarrc" 9>&1 >/dev/null 2>"$T/err")"
  cat "$CALLS"
}
# Items and brackets left of the notch, nearest the notch first.
layout() {
  grep -oE -- '--add (item [^ ]+ q|bracket (theme|okiro|todo)_bracket)' <<<"$1" | awk '{ print $3 }' | paste -sd' ' -
}

theme='"theme": {"enabled": false}'
okiro='"okiro": {"enabled": false}'
todos='"todos": []'
T_ITEMS="theme theme_bracket" O_ITEMS="okiro okiro_bracket" D_ITEMS="todo.personal todo.work todo_bracket"
while IFS='|' read -r off want; do
  is "layout without: ${off:-nothing}" "$(layout "$(rc "{\"widgets\": {$off}}")")" "$want"
done <<EOT
|spacer.notch_gap $T_ITEMS spacer.theme_okiro $O_ITEMS spacer.okiro_todo $D_ITEMS
$okiro|spacer.notch_gap $T_ITEMS spacer.theme_todo $D_ITEMS
$theme|spacer.notch_gap $O_ITEMS spacer.okiro_todo $D_ITEMS
$todos|spacer.notch_gap $T_ITEMS spacer.theme_okiro $O_ITEMS
$theme, $okiro|spacer.notch_gap $D_ITEMS
$okiro, $todos|spacer.notch_gap $T_ITEMS
$theme, $todos|spacer.notch_gap $O_ITEMS
$theme, $okiro, $todos|
EOT

on="$(rc '{}')"
created="$(grep -- '--add item okiro q' <<<"$on" || true)"
for prop in icon=󰒲 icon.color=0xffa6adc8 label= label.drawing=off background.drawing=off icon.width=32 icon.align=center; do
  has "the item starts with $prop" "$created " " $prop "
done
is "the item listens to clicks only" "$(grep -oE -- '--subscribe okiro .* --add' <<<"$on")" "--subscribe okiro mouse.clicked --add"
lacks "the item has no popup or label spacing" "$created" 'popup\|label\.padding\|label=[^ ]'
# button ITEM: what sketchybarrc sets on ITEM and its bracket, without the glyph, colour and event handling.
button() {
  grep -- "--add item $1 q" <<<"$on" | sed -E "s/ --subscribe .*--set $1_bracket / | /; s/.*--set $1 //; s/ script=[^|]*/ /; s/(icon|icon\.color|update_freq)=[^ ]* //g; s/  +/ /g"
}
has "the theme button has a fixed width" "$(button theme)" 'icon\.width=32 icon\.align=center .*| background'
is "okiro and theme are the same button" "$(button okiro)" "$(button theme)"
lacks "no popup rows" "$on" 'popup\.okiro\|--add item okiro\.'
clock="$(grep -- '--add item clock right' <<<"$on" || true)"
has "opening the clock closes the other popups" "$clock" 'click_script=.*--set todo.work popup.drawing=off'
lacks "opening the clock leaves okiro alone" "$clock" 'okiro'
is "a reload syncs with the daemon" "$(tail -1 <<<"$on")" "okiro --bar-sync"

lacks "nothing of okiro is left when it is disabled" "$(rc "{\"widgets\": {$okiro}}")" okiro

moved="$(rc '{"widgets": {"okiro": {"bin": "~/my tools/okiro"}}}')"
if grep -qF -- "/okiro.sh $(printf '%q' "$T/home/my tools/okiro") 0xffa6adc8 " <<<"$moved"; then ok "bin: ~ and spaces"; else fail "bin: ~ and spaces"; fi
is "bin: a reload syncs with the configured binary" "$(tail -1 <<<"$moved")" "okiro --bar-sync"
lacks "bin: a missing binary is not run" "$(rc '{"widgets": {"okiro": {"bin": "/nowhere/okiro"}}}')" '^okiro '
for odd in '"okiro": false' '"okiro": {"enabled": "no"}' '"okiro": {"bin": 7}' '"okiro": {"enabled": 0, "bin": ["x"]}'; do
  got="$(rc "{\"widgets\": {$odd}}")"
  if [[ "$got" == "$on" ]] && grep -q 'ignoring widgets.okiro' "$T/err"; then ok "ignored: $odd"; else fail "ignored: $odd"; fi
done

# ===== plugins/okiro.sh =====
BIN="$T/home/.local/bin/okiro"
# event SENDER [BUTTON]: the commands the plugin runs, with $DAEMON applied; anything it prints is an error.
event() {
  : >"$CALLS"
  NAME=okiro SENDER="$1" BUTTON="${2:-}" bash "$ROOT/sketchybar/plugins/okiro.sh" "$BIN" 0xffa6adc8 >>"$CALLS" 2>&1 || true
  cat "$CALLS"
}
OFFLINE="sketchybar --set okiro icon=󰒲 icon.color=0xffa6adc8 label= label.drawing=off"

while IFS='|' read -r name sender button command; do
  export DAEMON=up
  is "$name" "$(event "$sender" "$button")" "okiro $command"
  tried="okiro $command"
  if [[ "$command" == --toggle ]]; then
    tried+=$'\n'"okiro --bar-sync"
    export DAEMON=rejects
    is "$name, toggle refused" "$(event "$sender" "$button")" "$tried"
  fi
  export DAEMON=down
  is "$name, daemon down" "$(event "$sender" "$button")" "$tried"$'\n'"$OFFLINE"
  is "$name, not installed" "$(BIN=/nowhere/okiro event "$sender" "$button")" "$OFFLINE"
done <<'EOT'
left click|mouse.clicked|left|--toggle
right click|mouse.clicked|right|--toggle
a click without a button|mouse.clicked||--toggle
a forced update|forced||--bar-sync
a routine update|routine||--bar-sync
EOT
is "another event does nothing" "$(event mouse.exited.global)" ""

# ===== proofs/okiro.sh =====
# A copy of the proof whose agent-app.sh prints its directory and fails, so a run ends before it reaches a VM.
mkdir -p "$T/checkout/scripts/proofs" "$T/elsewhere/build"
cp "$ROOT/scripts/proofs/okiro.sh" "$T/checkout/scripts/proofs/okiro.sh"
printf '#!/bin/sh\necho "in $(pwd -P)" >&2\nexit 1\n' >"$T/checkout/scripts/agent-app.sh"
cp "$BIN" "$T/elsewhere/build/okiro"
echo "not a program" >"$T/elsewhere/build/notes"
chmod +x "$T/checkout/scripts/agent-app.sh"
CHECKOUT="$(cd "$T/checkout" && pwd -P)"
ELSEWHERE="$(cd "$T/elsewhere" && pwd -P)"
# proof SCRIPT OKIRO_BIN: what SCRIPT prints and its exit code, run from a directory outside any git repository.
proof() { (cd "$ELSEWHERE" && rc=0 && { OKIRO_BIN="$2" bash "$1" 2>&1 || rc=$?; } && echo "exit $rc"); }

for refused in /nowhere/okiro build/missing build/notes build "$ELSEWHERE/build/notes"; do
  is "proof: refuses OKIRO_BIN=$refused" "$(proof "$CHECKOUT/scripts/proofs/okiro.sh" "$refused")" \
    "OKIRO_BIN=$refused is not an executable okiro build"$'\n'"exit 1"
done
for given in build/okiro "$ELSEWHERE/build/okiro"; do
  for script in "$CHECKOUT/scripts/proofs/okiro.sh" ../checkout/scripts/proofs/okiro.sh; do
    is "proof: ${script%%/*}/… uses OKIRO_BIN=$given" "$(proof "$script" "$given")" \
      "okiro build under test: $ELSEWHERE/build/okiro"$'\n'"in $CHECKOUT"$'\n'"exit 1"
  done
done
# scripts/prove runs a proof by a path relative to the checkout, which cd looks up in CDPATH first.
mkdir -p "$T/decoy/scripts/proofs"
is "proof: CDPATH does not move it to another checkout" \
  "$(cd "$CHECKOUT" && rc=0 && { CDPATH="$T/decoy" OKIRO_BIN="$ELSEWHERE/build/okiro" bash scripts/proofs/okiro.sh 2>&1 || rc=$?; } && echo "exit $rc")" \
  "okiro build under test: $ELSEWHERE/build/okiro"$'\n'"in $CHECKOUT"$'\n'"exit 1"

exit $bad
