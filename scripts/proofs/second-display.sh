#!/usr/bin/env bash
# An ultrawide second display: its space mirrors space 2, a window sent off it is shrunk to fit, and one on it is snapped
# to that display. Edge, because AppKit apps restore their last frame after a send, which hides a bad one.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

EDGE='yabai -m query --windows | jq -e --argjson d "$(yabai -m query --displays --display 1 | jq .frame)" "any(.[]; .app == \"Microsoft Edge\" and'
edge() { scripts/ui run 'yabai -m query --windows | jq -c ".[] | select(.app == \"Microsoft Edge\") | {space, display, frame}"'; }
# to_external X Y W H: puts Edge on the second display with that frame (relative to the display) and focuses it.
to_external() {
  scripts/ui run "w=\$(yabai -m query --windows | jq 'first(.[] | select(.app == \"Microsoft Edge\")).id')
yabai -m query --windows --window \$w | jq -e '.display == 2' >/dev/null || yabai -m window \$w --space \$(yabai -m query --spaces | jq length)
until yabai -m query --windows --window \$w | jq -e '.display == 2' >/dev/null; do :; done
x=\$(yabai -m query --displays --display 2 | jq '.frame.x | floor')
yabai -m window \$w --move abs:\$((x + $1)):$2; yabai -m window \$w --resize abs:$3:$4" >/dev/null
  # The focused-window query is what a send acts on; has-focus can stay false for the window it returns.
  scripts/ui until "yabai -m window --focus \$(yabai -m query --windows | jq 'first(.[] | select(.app == \"Microsoft Edge\")).id') 2>/dev/null; yabai -m query --windows --window | jq -e '.app == \"Microsoft Edge\" and .display == 2 and .frame.w == $3 and .frame.h == $4'" >/dev/null \
    || { echo "Edge is not $3x$4 and focused on the second display: $(edge)"; exit 1; }
}

trap 'scripts/ui run "pkill -x virtualdisplay" >/dev/null || true' EXIT
scripts/ui run 'nohup virtualdisplay 3440 1440 >/tmp/virtualdisplay.log 2>&1 &'
scripts/ui until --timeout 20 'tail -20 ~/agent-logs/spacesd.log | grep "mirror connect: complete (1 pairs)" && test "$(yabai -m query --spaces | jq "[.[].display] | @csv")" = "\"1,1,2\""' >/dev/null \
  || { echo "the second display did not get a mirror space: $(scripts/ui logs spacesd 10)"; exit 1; }
echo "ok second display -> space 3 mirrors space 2"

for cmd in focus send; do
  if out="$(scripts/ui spacesd "$cmd" w2)"; then echo "$cmd w2 took display 2's space for workspace 2: $out"; exit 1; fi
  grep -q 'no space w2' <<<"$out" || { echo "$cmd w2: $out"; exit 1; }
done
scripts/ui spacesd focus 3 >/dev/null || { echo "focus 3: display 2's bar item is refused"; exit 1; }
echo "ok workspace 2 is refused, display 2's space 3 is not"

scripts/ui key alt+1
scripts/ui run 'open -a "Microsoft Edge"'
scripts/ui until --timeout 60 'yabai -m query --windows | jq -e "any(.[]; .app == \"Microsoft Edge\")"' >/dev/null

UNDER_BAR='.frame.x == \$d.x and .frame.y == \$d.y + 39 and .frame.w == \$d.w and .frame.h == \$d.h - 39)"'
to_external 0 39 3440 1401
scripts/ui key shift+alt+1
scripts/ui until "$EDGE .space == 2 and $UNDER_BAR" >/dev/null || { echo "shift+alt+1: Edge is $(edge)"; exit 1; }
echo "ok shift+alt+1 -> 3440x1401 window fills the primary display under the bar"

to_external 200 39 1000 600
scripts/ui key shift+alt+1
# It lands under the bar, so a fit has to move it.
scripts/ui until "$EDGE .space == 2 and .frame.y == \\\$d.y + 39 and .frame.w == 1000 and .frame.h == 600)\"" >/dev/null || { echo "shift+alt+1: Edge is $(edge)"; exit 1; }
echo "ok shift+alt+1 -> 1000x600 window keeps its size"

# macOS keeps the share of free space above a window, so this one lands at 0,39 and only its width is wrong.
to_external 0 257 1920 900
scripts/ui key shift+alt+1
scripts/ui until "$EDGE .space == 2 and .frame.x == 0 and .frame.y == \\\$d.y + 39 and .frame.w == \\\$d.w and .frame.h == 900)\"" >/dev/null || { echo "shift+alt+1: the wide window is $(edge)"; exit 1; }
echo "ok shift+alt+1 -> 1920x900 window only loses width"

# A window that lands without needing a fit is the one whose frame yabai keeps from the old display.
to_external 2600 300 800 600
scripts/ui key shift+alt+1
scripts/ui until "$EDGE .space == 2)\"" >/dev/null || { echo "shift+alt+1: Edge is $(edge)"; exit 1; }
scripts/ui key alt+f
scripts/ui until "$EDGE .space == 2 and $UNDER_BAR" >/dev/null || { echo "alt+f after a send: Edge is $(edge)"; exit 1; }
echo "ok alt+f after shift+alt+1 -> maximized on the primary display"

# On the second display, whose origin is not 0,0, the frames are that display's own.
to_external 200 300 1000 600
external() {
  scripts/ui key "$1"
  scripts/ui until "${EDGE/--display 1/--display 2} .display == 2 and $3)\"" >/dev/null || { echo "$1 on the second display: Edge is $(edge)"; exit 1; }
  echo "ok $1 on the second display -> $2"
}
external alt+c "centered at 1000x600" '.frame.x == \$d.x + 1220 and .frame.y == \$d.y + 440 and .frame.w == 1000 and .frame.h == 600'
external alt+h "left half" '.frame.x == \$d.x and .frame.y == \$d.y + 39 and .frame.w == 1720 and .frame.h == \$d.h - 39'
external alt+l "right half" '.frame.x == \$d.x + 1720 and .frame.y == \$d.y + 39 and .frame.w == 1720 and .frame.h == \$d.h - 39'
external alt+f "maximized" '.frame.x == \$d.x and .frame.y == \$d.y + 39 and .frame.w == \$d.w and .frame.h == \$d.h - 39'

scripts/ui spacesd create wide >/dev/null
scripts/ui until 'test "$(yabai -m query --spaces | jq "[.[].display] | @csv")" = "\"1,1,1,2,2\""' >/dev/null || { echo "create: spaces are $(scripts/ui yabai query --spaces)"; exit 1; }
# Both displays show the moving pair, and moving a visible space crashes Dock.
pairs="$(scripts/ui run 'cat ~/.config/spacesd/mirrors')"
dock="$(scripts/ui run 'pgrep -x Dock')"
scripts/ui spacesd move left >/dev/null || { echo "move left: $(scripts/ui logs spacesd 10)"; exit 1; }
swapped="$(tail -1 <<<"$pairs")"$'\n'"$(head -1 <<<"$pairs")"
scripts/ui until "test \"\$(cat ~/.config/spacesd/mirrors)\" = '$swapped'" >/dev/null || { echo "move left: pairs are $(scripts/ui run 'cat ~/.config/spacesd/mirrors'), not $swapped"; exit 1; }
scripts/ui spacesd move right >/dev/null || { echo "move right: $(scripts/ui logs spacesd 10)"; exit 1; }
scripts/ui until "test \"\$(cat ~/.config/spacesd/mirrors)\" = '$pairs'" >/dev/null || { echo "move right: pairs are $(scripts/ui run 'cat ~/.config/spacesd/mirrors'), not $pairs"; exit 1; }
[[ "$(scripts/ui run 'pgrep -x Dock')" == "$dock" ]] || { echo "moving a pair crashed Dock"; exit 1; }
echo "ok a workspace and its mirror move left and right together, Dock alive"

to_external 0 39 3440 1401
# Two windows, because a drain moves several at once.
scripts/ui key cmd+n
TWO='yabai -m query --windows | jq -e --argjson d "$(yabai -m query --displays --display 1 | jq .frame)" "[.[] | select(.app == \"Microsoft Edge\"'
scripts/ui until "$TWO and .display == 2 and .frame.w > \\\$d.w)] | length == 2\"" >/dev/null || { echo "cmd+n: Edge is $(edge)"; exit 1; }
scripts/ui key alt+w
scripts/ui until "$TWO and .space == 2 and .frame.x >= 0 and .frame.y >= \\\$d.y + 39 and .frame.x + .frame.w <= \\\$d.w and .frame.y + .frame.h <= \\\$d.h)] | length == 2\"" >/dev/null || { echo "alt+w: Edge is $(edge)"; exit 1; }
scripts/ui until 'test "$(yabai -m query --spaces | jq "[.[].display] | @csv")" = "\"1,1,2\""' >/dev/null || { echo "alt+w: spaces are $(scripts/ui yabai query --spaces)"; exit 1; }
echo "ok alt+w -> both of the closed mirror's windows fit on the primary display"
scripts/ui run "yabai -m window \$(yabai -m query --windows | jq 'last(.[] | select(.app == \"Microsoft Edge\")).id') --close"
scripts/ui until "$TWO)] | length == 1\"" >/dev/null || { echo "close: Edge is $(edge)"; exit 1; }

to_external 0 39 3440 1401
scripts/ui key shift+alt+g
scripts/ui until "$EDGE .space == 1 and $UNDER_BAR" >/dev/null || { echo "shift+alt+g: Edge is $(edge)"; exit 1; }
scripts/ui until 'yabai -m query --windows --window | jq -e ".app == \"Microsoft Edge\" and .space == 1"' >/dev/null || { echo "shift+alt+g: Edge is not focused"; exit 1; }
echo "ok shift+alt+g -> fits on space 1 and stays focused"
