#!/usr/bin/env bash
# A pinned app's hotkey brings its window on space 1 forward from another space.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

scripts/ui run 'cat >~/.config/kuukan/config.json <<'\''EOF'\''
{
  "pinned_apps": [
    { "id": "TextEdit", "app": "TextEdit", "icon": "󰈙", "bar": true, "hotkey": "alt - t", "yabai_rule": "^TextEdit$" }
  ]
}
EOF'
scripts/agent-app.sh sync

scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 1)"' >/dev/null \
  || { echo "TextEdit window did not land on space 1"; exit 1; }
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null

scripts/ui key alt+t
scripts/ui until 'yabai -m query --windows --window | jq -e ".app == \"TextEdit\" and .space == 1"' >/dev/null \
  || { echo "alt+t: focused $(scripts/ui run 'yabai -m query --windows --window | jq -c "{app,space}"'); $(scripts/ui logs spacesd 5)"; exit 1; }
logs="$(scripts/ui logs spacesd 20)"
grep -q 'app: TextEdit (wid=' <<<"$logs" || { echo "spacesd did not find TextEdit's window"; exit 1; }
echo "ok alt+t -> TextEdit focused on space 1"

# An app that opens while yabai is still reading its config, as at login, has no rule yet.
scripts/ui run 'pkill -x TextEdit; while pgrep -x TextEdit >/dev/null; do :; done
  while yabai -m rule --remove 0 2>/dev/null; do :; done'
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 2)"' >/dev/null \
  || { echo "TextEdit did not open on space 2 without a rule"; exit 1; }
scripts/ui run 'bash ~/.config/yabai/yabairc'
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 1)"' >/dev/null \
  || { echo "TextEdit opened before its rule and stayed on space 2"; exit 1; }
echo "ok a pinned app that opened before its rule moves to space 1"
