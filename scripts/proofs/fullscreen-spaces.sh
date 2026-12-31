#!/usr/bin/env bash
# A native fullscreen window's space sits between the workspaces: it gets no number, and with a second display every
# workspace keeps its mirror while the window is fullscreen on either display and after it leaves.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

state() { scripts/ui run 'yabai -m query --spaces | jq -c ".[] | [.index,.display,.\"is-native-fullscreen\",.uuid]"; cat ~/.config/spacesd/mirrors; ~/.config/kuukan/spacesd/bin/spacesd -m status'; }
# spaces DISPLAYS FULLSCREEN: the display of each space in order, and the index of the fullscreen one (null for none).
spaces() {
  scripts/ui until --timeout 15 "yabai -m query --spaces | jq -e '[.[].display] == $1 and (map(select(.\"is-native-fullscreen\").index) | first) == $2'" >/dev/null \
    || { echo "$3: $(state)"; exit 1; }
}
label() { scripts/ui until "sketchybar --query space.$1 | jq -e '.icon.value == \"$2\"'" >/dev/null || { echo "space.$1 is not $2: $(scripts/ui bar --query space.$1 | jq -c .icon.value)"; exit 1; }; }
toggle() {
  scripts/ui until --timeout 10 "yabai -m window --focus $wid 2>/dev/null; yabai -m query --windows --window | jq -e '.id == $wid and .\"has-focus\"'" >/dev/null || { echo "TextEdit is not focused: $(state)"; exit 1; }
  # macOS drops a toggle that arrives during a space animation, so ask again until the window has changed.
  scripts/ui until --timeout 20 "is() { yabai -m query --windows --window $wid | jq '.\"is-native-fullscreen\"'; }
was=\${was:-\$(is)}; test \"\$(is)\" != \"\$was\" && return 0
yabai -m window $wid --toggle native-fullscreen; end2=\$((SECONDS + 4)); while [ \"\$(is)\" = \"\$was\" ]; do [ \$SECONDS -ge \$end2 ] && return 1; done" >/dev/null || { echo "TextEdit does not toggle fullscreen: $(state)"; exit 1; }
}
same_pairs() { [[ "$(scripts/ui run 'cat ~/.config/spacesd/mirrors')" == "$pairs" ]] || { echo "$1 changed the pairs from $pairs: $(state)"; exit 1; }; }

trap 'scripts/ui run "pkill -x virtualdisplay" >/dev/null || true' EXIT
scripts/ui run 'while [ "$(yabai -m query --spaces | jq length)" -lt 3 ]; do yabai -m space --create || exit 1; done; nohup virtualdisplay 1920 1080 >/tmp/virtualdisplay.log 2>&1 &'
spaces '[1,1,1,2,2]' null "the second display did not get two mirrors"
scripts/ui until 'test "$(wc -l <~/.config/spacesd/mirrors)" -eq 2' >/dev/null
pairs="$(scripts/ui run 'cat ~/.config/spacesd/mirrors')"
# SketchyBar answers nothing for a while after a display change.
scripts/ui until --timeout 60 'sketchybar --query space.5 | jq -e ".icon.value == \"2\""' >/dev/null || { echo "the bar does not number the mirrors"; exit 1; }

scripts/ui key alt+1
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\")"' >/dev/null
wid="$(scripts/ui run 'yabai -m query --windows | jq "first(.[] | select(.app == \"TextEdit\")).id"')"

scripts/ui run "yabai -m window $wid --space 2"
toggle
spaces '[1,1,1,1,2,2]' 3 "fullscreen on display 1"
label 3 󰊓
label 4 2
label 6 2
same_pairs "fullscreen on display 1"
scripts/ui key alt+2
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 4' >/dev/null || { echo "alt+2 past a fullscreen space: $(state)"; exit 1; }
echo "ok display 1: fullscreen space unnumbered, alt+2 -> workspace 2, pairs kept"
toggle
spaces '[1,1,1,2,2]' null "leaving fullscreen on display 1"

scripts/ui run "yabai -m window $wid --space 4"
toggle
spaces '[1,1,1,2,2,2]' 5 "fullscreen on display 2"
label 5 󰊓
label 6 2
same_pairs "fullscreen on display 2"
# The empty last mirror is what a miscounted sweep destroys, on the next space change.
scripts/ui spacesd focus w2 >/dev/null
scripts/ui spacesd focus w1 >/dev/null
toggle
spaces '[1,1,1,2,2]' null "leaving fullscreen on display 2"
same_pairs "leaving fullscreen on display 2"
echo "ok display 2: both mirrors survive a fullscreen window"
