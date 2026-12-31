#!/usr/bin/env bash
# A named space is created, moved left and right with shift+alt+h/l (its name travels with it) and
# destroyed with alt+w. The name dialogs of alt+n/alt+r are out of the VM's reach; create is what they run.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

count() { scripts/ui run 'yabai -m query --spaces | jq length'; }
on() { scripts/ui until "test \"\$(yabai -m query --spaces --space | jq .index)\" = $1" || { echo "$2: not on space $1"; exit 1; }; }
named() { scripts/ui until "sketchybar --query space.$1 | jq -e '.icon.value | endswith(\" proofspace\")'" >/dev/null || { echo "$2: space.$1 does not carry the name"; exit 1; }; }

scripts/ui run 'while [ "$(yabai -m query --spaces | jq length)" -lt 3 ]; do yabai -m space --create || exit 1; done'
n="$(count)"
scripts/ui spacesd create proofspace
last=$((n + 1))
on "$last" create
named "$last" create
echo "ok create -> space $last, named"

scripts/ui spacesd rename "" >/dev/null
scripts/ui until "sketchybar --query space.$last | jq -e '.icon.value == \"$((last - 1))\"'" >/dev/null || { echo "rename \"\": space.$last keeps its name"; exit 1; }
scripts/ui spacesd rename proofspace >/dev/null
named "$last" rename
echo "ok rename \"\" clears the name, rename sets it again"

# A names file that cannot be replaced, as on a full disk.
trap 'scripts/ui run "chflags nouchg ~/.config/spacesd/names" >/dev/null || true' EXIT
scripts/ui run 'chflags uchg ~/.config/spacesd/names'
out="$(scripts/ui spacesd rename latespace)"
grep -q 'not saved yet' <<<"$out" || { echo "rename that cannot be saved: $out"; exit 1; }
scripts/ui run 'chflags nouchg ~/.config/spacesd/names'
scripts/ui until --timeout 12 'grep -q latespace ~/.config/spacesd/names' >/dev/null || { echo "the name was not saved later: $(scripts/ui logs spacesd 10)"; exit 1; }
scripts/ui spacesd rename proofspace >/dev/null
named "$last" "rename after a failed save"
echo "ok a name that could not be saved is reported, then saved"

# Moves in quick succession, with a window on the space that must keep its focus. Moving a visible space crashes Dock.
dock="$(scripts/ui run 'pgrep -x Dock')"
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 "yabai -m query --windows --window | jq -e '.app == \"TextEdit\" and .space == $last'" >/dev/null || { echo "TextEdit is not focused on space $last"; exit 1; }
out="$(scripts/ui run 'for d in left right left right left; do ~/.config/kuukan/spacesd/bin/spacesd -m move $d || exit 1; done')" || { echo "quick moves: $out"; exit 1; }
on "$n" "quick moves"
named "$n" "quick moves"
[[ "$(scripts/ui run 'pgrep -x Dock')" == "$dock" ]] || { echo "quick moves: Dock crashed"; exit 1; }
scripts/ui until "yabai -m query --windows --window | jq -e '.app == \"TextEdit\" and .space == $n'" >/dev/null || { echo "quick moves: TextEdit lost focus: $(scripts/ui yabai query --windows)"; exit 1; }
echo "ok five moves in a row -> space $n, name and focus kept, Dock alive"
scripts/ui key shift+alt+l
on "$last" "shift+alt+l"
scripts/ui key shift+alt+h
on "$n" "shift+alt+h"
scripts/ui key shift+alt+l
on "$last" "shift+alt+l"
named "$last" "shift+alt+l"
scripts/ui run 'pkill -x TextEdit'
echo "ok shift+alt+h and shift+alt+l -> space $last, name moved with it"

scripts/ui key alt+w
scripts/ui until "test \"\$(yabai -m query --spaces | jq length)\" = $n" || { echo "alt+w: still $(count) spaces"; exit 1; }
scripts/ui until 'out="$(spacesd -m status)"; ! grep -q proofspace <<<"$out"' || { echo "alt+w: the name outlived the space"; exit 1; }
echo "ok alt+w -> $n spaces, name pruned"

# Destroy a middle space and confirm the following space shifts down with its name intact.
scripts/ui spacesd create midspace
scripts/ui spacesd create tailspace
mid=$((n + 1))
scripts/ui key "alt+$((mid - 1))"
on "$mid" "focus midspace"
scripts/ui key alt+w
scripts/ui until "test \"\$(yabai -m query --spaces | jq length)\" = $mid" || { echo "mid alt+w: still $(count) spaces"; exit 1; }
scripts/ui until "sketchybar --query space.$mid | jq -e '.icon.value | endswith(\" tailspace\")'" >/dev/null || { echo "mid alt+w: tailspace lost its name"; exit 1; }
scripts/ui until 'out="$(spacesd -m status)"; ! grep -q midspace <<<"$out"' || { echo "mid alt+w: midspace name outlived it"; exit 1; }
echo "ok mid alt+w -> tailspace shifted to $mid"

# Stray CLI args and duplicate daemon launches must refuse without unlinking the live socket.
scripts/ui run 'set +e; ~/.config/kuukan/spacesd/bin/spacesd status >/dev/null 2>&1; t=$?; ~/.config/kuukan/spacesd/bin/spacesd >/dev/null 2>&1; d=$?; test "$t" -eq 2 && test "$d" -eq 1' || { echo "cli guard failed"; exit 1; }
scripts/ui spacesd status >/dev/null || { echo "cli guard broke live spacesd socket"; exit 1; }
echo "ok cli guards keep live socket intact"
