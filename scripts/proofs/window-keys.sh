#!/usr/bin/env bash
# alt+f, alt+h, alt+l and alt+c place the focused window under the bar, and shift+alt+2 sends it to another space.
# Terminal sizes by whole text cells; Calculator has a fixed size, so it can only be centered.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

win() { scripts/ui run "yabai -m query --windows | jq -rc '.[] | select(.app == \"${2:-TextEdit}\") | $1'"; }
# framed WHAT CONDITION [APP]: waits until APP's .frame meets the jq condition, where $d is the display's frame.
framed() {
  scripts/ui until "yabai -m query --windows | jq -e --argjson d \"\$(yabai -m query --displays --display | jq .frame)\" 'any(.[]; .app == \"${3:-TextEdit}\" and (.frame | $2))'" >/dev/null \
    || { echo "$1: frame is $(win .frame "${3:-TextEdit}")"; exit 1; }
  echo "ok $1"
}
# replies WHAT PATTERN ARGS...: runs spacesd -m ARGS and matches its reply.
replies() {
  local what="$1" want="$2" reply
  shift 2
  reply="$(scripts/ui spacesd "$@" || true)"
  # shellcheck disable=SC2053 # a pattern
  [[ "$reply" == $want ]] || { echo "$what: $reply"; exit 1; }
}
focused() { scripts/ui until --timeout 30 "yabai -m query --windows | jq -e 'any(.[]; .app == \"$1\" and .\"has-focus\")'" >/dev/null; }

FULL='.x == $d.x and .y == $d.y + 39 and .w == $d.w and .h == $d.h - 39'
LEFT='.x == $d.x and .y == $d.y + 39 and .w == ($d.w / 2 | floor) and .h == $d.h - 39'
RIGHT='.x == $d.x + ($d.w / 2 | floor) and .y == $d.y + 39 and .x + .w == $d.x + $d.w and .h == $d.h - 39'
CENTERED='(.x + .w / 2 - ($d.x + $d.w / 2) | fabs) <= 1 and (.y + .h / 2 - ($d.y + 39 + ($d.h - 39) / 2) | fabs) <= 1'

scripts/ui run 'while [ "$(yabai -m query --spaces | jq length)" -lt 3 ]; do yabai -m space --create || exit 1; done'
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2'
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 2 and .\"has-focus\")"' >/dev/null

scripts/ui key alt+f
framed "alt+f -> fills the area under the bar" "$FULL"
replies "maximize when maximized" "ok: window "*" maximized" maximize
echo "ok maximize again -> still ok"
scripts/ui key alt+h
framed "alt+h -> left half" "$LEFT"
scripts/ui key alt+l
framed "alt+l -> right half, from where the left one ends to the edge" "$RIGHT"

scripts/ui run 'yabai -m window --move abs:40:90; yabai -m window --resize abs:600:400'
framed "a 600x400 window off center" '.x == 40 and .y == 90 and .w == 600 and .h == 400'
scripts/ui key alt+c
framed "alt+c -> centered at 600x400" ".w == 600 and .h == 400 and $CENTERED"
replies "snap to no half" "err: snap left|right" snap top

scripts/ui key shift+alt+2
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 3)"' >/dev/null || { echo "shift+alt+2: window on space $(win .space)"; exit 1; }
echo "ok shift+alt+2 -> window on space 3"

scripts/ui run 'open -a Terminal'
focused Terminal
for side in left right; do replies "snap $side on Terminal" "ok: window "*" snapped $side" snap "$side"; done
framed "Terminal -> right half, to the nearest text cell" '.x == $d.w / 2 and .y == $d.y + 39 and (.x + .w - $d.w | fabs) < 32' Terminal

scripts/ui run 'open -a Calculator'
focused Calculator
before="$(win .frame Calculator)"
wid="$(win .id Calculator)"
replies "maximize on Calculator" "err: window $wid refused the frame" maximize
for chord in alt+f:maximize alt+h:"snap left" alt+l:"snap right"; do
  scripts/ui key "${chord%%:*}"
  # The first refusal of maximize is the one above.
  [[ "$chord" == alt+f:* ]] && times=2 || times=1
  scripts/ui until "test \"\$(grep -ac '${chord#*:}: window $wid refused' ~/agent-logs/spacesd.log)\" -ge $times" >/dev/null || { echo "${chord%%:*} did not reach spacesd"; exit 1; }
  [[ "$(win .frame Calculator)" == "$before" ]] || { echo "${chord%%:*} moved Calculator: $before -> $(win .frame Calculator)"; exit 1; }
done
echo "ok alt+f, alt+h and alt+l on a fixed-size window -> refused, frame unchanged"
size="$(win '"\(.frame.w) \(.frame.h)"' Calculator)"
scripts/ui key alt+c
framed "alt+c on a fixed-size window -> centered" ".w == ${size% *} and .h == ${size#* } and $CENTERED" Calculator
