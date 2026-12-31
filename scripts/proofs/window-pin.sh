#!/usr/bin/env bash
# shift+alt+p pins the focused window above normal windows on every Space, whichever window has the focus. On another
# Space, without a click, alt+l snaps it and shift+alt+p unpins it there.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

win() { scripts/ui run "yabai -m query --windows | jq -rc '.[] | select(.app == \"$1\") | {id, space, \"sub-layer\", \"is-sticky\", \"has-focus\", \"is-visible\", frame}'" || true; }

scripts/ui run 'while [ "$(yabai -m query --spaces | jq length)" -lt 3 ]; do yabai -m space --create || exit 1; done'
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null

scripts/ui run 'open -a Calculator'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"Calculator\" and .space == 2)"' >/dev/null
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 2 and .\"has-focus\")"' >/dev/null

# Place Calculator and TextEdit overlapping, with space to click each unambiguously.
scripts/ui run '
cw="$(yabai -m query --windows | jq -r ".[] | select(.app == \"Calculator\") | .id" | head -n1)"
tw="$(yabai -m query --windows | jq -r ".[] | select(.app == \"TextEdit\") | .id" | head -n1)"
yabai -m window "$cw" --move abs:100:120 || true
yabai -m window "$tw" --move abs:260:180 || true
yabai -m window "$tw" --resize abs:500:400 || true
'

# Pin TextEdit with shift+alt+p.
scripts/ui key shift+alt+p
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .\"sub-layer\" == \"above\" and .\"is-sticky\" == true)"' >/dev/null \
  || { echo "shift+alt+p pin failed: $(win TextEdit)"; exit 1; }
scripts/ui until 'out="$(spacesd -m status)" && grep -q -- "pinned=1" <<<"$out"' >/dev/null \
  || { echo "expected pinned=1 in spacesd status: $(scripts/ui spacesd status)"; exit 1; }
echo "ok shift+alt+p -> TextEdit pinned (above + sticky + border)"

# Focus Calculator: Calculator gets focus while TextEdit stays pinned on top.
scripts/ui click 160 320
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"Calculator\" and .\"has-focus\") and any(.[]; .app == \"TextEdit\" and .\"sub-layer\" == \"above\" and .\"is-sticky\" == true and .\"is-visible\" == true)"' >/dev/null \
  || { echo "Calculator focus failed: calc=$(win Calculator) te=$(win TextEdit)"; exit 1; }
echo "ok unfocused pinned TextEdit stays above focused Calculator"

# Refocus TextEdit and switch to workspace 2 (space 3): TextEdit follows and stays visible + above.
scripts/ui click 500 350
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .\"has-focus\")"' >/dev/null \
  || { echo "TextEdit refocus failed: $(win TextEdit)"; exit 1; }
scripts/ui key alt+2
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 3' >/dev/null
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .\"is-visible\" == true and .\"sub-layer\" == \"above\" and .\"is-sticky\" == true)"' >/dev/null \
  || { echo "pinned TextEdit did not follow to space 3: $(win TextEdit)"; exit 1; }
echo "ok pinned window followed to space 3"

# Snap and unpin immediately on space 3 without clicking (exercises spacesd AX fallback).
scripts/ui key alt+l
scripts/ui until 'yabai -m query --windows | jq -e --argjson d "$(yabai -m query --displays --display | jq .frame)" "any(.[]; .app == \"TextEdit\" and .frame.x == \$d.w / 2 and .frame.y == 39 and .frame.w == \$d.w / 2 and .frame.h == \$d.h - 39)"' >/dev/null \
  || { echo "alt+l on the pinned window failed: $(win TextEdit)"; exit 1; }
echo "ok alt+l -> pinned window on the right half of space 3"
scripts/ui key shift+alt+p
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .\"sub-layer\" == \"normal\" and .\"is-sticky\" == false and .space == 3)"' >/dev/null \
  || { echo "shift+alt+p unpin failed: $(win TextEdit)"; exit 1; }
scripts/ui until 'out="$(spacesd -m status)" && grep -q -- "pinned=0" <<<"$out"' >/dev/null \
  || { echo "expected pinned=0 after unpin: $(scripts/ui spacesd status)"; exit 1; }
echo "ok shift+alt+p -> unpinned on space 3 (border removed)"

# Switching back to space 2 leaves TextEdit on space 3.
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 3 and .\"is-visible\" == false)"' >/dev/null \
  || { echo "unpinned TextEdit did not stay on space 3: $(win TextEdit)"; exit 1; }
echo "ok unpinned window stayed on space 3"
