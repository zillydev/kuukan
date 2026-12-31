#!/usr/bin/env bash
# A window restored from minimized counts as on screen: closing its app's other window keeps focus on the app instead
# of auto-focusing another app's window.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

windows() { scripts/ui run 'yabai -m query --windows | jq -c ".[] | {id,app,space,focus:.\"has-focus\",min:.\"is-minimized\"}"'; }
until_window() { # id, jq condition on it, what to say when it never holds
  scripts/ui until --timeout 10 "yabai -m query --windows --window $1 | jq -e '$2'" >/dev/null || { echo "$3: $(windows)"; exit 1; }
}
trap 'scripts/ui run "pkill -x Terminal" >/dev/null || true' EXIT

scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 2)"' >/dev/null
scripts/ui run 'open -a Terminal'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"Terminal\" and .\"has-focus\")"' >/dev/null
first="$(scripts/ui run 'yabai -m query --windows | jq "first(.[] | select(.app == \"Terminal\")).id"')"
scripts/ui key cmd+n
scripts/ui until --timeout 10 'yabai -m query --windows | jq -e "[.[] | select(.app == \"Terminal\")] | length == 2"' >/dev/null
second="$(scripts/ui run "yabai -m query --windows | jq 'first(.[] | select(.app == \"Terminal\" and .id != $first)).id'")"

scripts/ui run "yabai -m window $first --minimize"
until_window "$first" '."is-minimized"' "the first window is not minimized"
scripts/ui run "yabai -m window --deminimize $first"
until_window "$first" '."is-minimized" | not' "the first window is not restored"
scripts/ui run "yabai -m window $second --focus"
until_window "$second" '."has-focus"' "the second window is not focused"

scripts/ui key cmd+w
scripts/ui until "yabai -m query --windows | jq -e 'all(.[]; .id != $second)'" >/dev/null
until_window "$first" '."has-focus"' "focus left Terminal although its restored window is on screen"
logs="$(scripts/ui logs spacesd 20)"
if grep -q "autofocus:" <<<"$logs"; then echo "spacesd moved focus: $logs"; exit 1; fi
echo "ok closing the other window keeps focus on the restored one"
