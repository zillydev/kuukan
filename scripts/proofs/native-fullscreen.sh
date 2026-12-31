#!/usr/bin/env bash
# fn+f takes the focused window into native fullscreen and back, ending its Theater mode first, and refuses a window that
# is pinned or has no fullscreen. macOS has a fn+f of its own, so spacesd's log shows who acted.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

state() { scripts/ui run 'yabai -m query --spaces | jq -c ".[] | [.index,.\"is-visible\",.\"is-native-fullscreen\"]"; yabai -m query --windows | jq -c ".[] | [.id,.app,.space,.\"sub-layer\",.\"is-sticky\",.frame]"; ~/.config/kuukan/spacesd/bin/spacesd -m status | head -1; tail -n 5 ~/agent-logs/spacesd.log'; }
fail() { echo "$1: $(state)"; exit 1; }
logged() { scripts/ui run "grep -ac '$1' ~/agent-logs/spacesd.log || true"; }
# press WHAT: fn+f, answered by a new "fullscreen: window N WHAT" in spacesd's log.
press() {
  local before
  before="$(logged "fullscreen: window .* $1")"
  scripts/ui key fn+f
  scripts/ui until "test \"\$(grep -ac 'fullscreen: window .* $1' ~/agent-logs/spacesd.log)\" -eq $((before + 1))" >/dev/null || fail "fn+f: spacesd did not log '$1'"
}
# on_screen true|false: a fullscreen space is on screen or none is, and TextEdit there has the focus.
on_screen() {
  scripts/ui until --timeout 10 "yabai -m query --spaces --space | jq -e '.\"is-native-fullscreen\" == $1' && yabai -m query --windows --window | jq -e '.app == \"TextEdit\"'" >/dev/null || fail "$2"
}
focused() { scripts/ui until --timeout 30 "yabai -m query --windows --window | jq -e '.app == \"$1\" and .space == 2'" >/dev/null || fail "$1 is not focused on space 2"; }

scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null
scripts/ui run 'open -a Calculator'
focused Calculator
spaces="$(scripts/ui run 'yabai -m query --spaces | jq -c "[.[].uuid]"')"
calculator="$(scripts/ui run 'yabai -m query --windows --window | jq -c "[.id,.frame]"')"
press "has no native fullscreen"
reply="$(scripts/ui spacesd fullscreen || true)"
[[ "$reply" == "err: window "*" has no native fullscreen" ]] || fail "fullscreen on Calculator: $reply"
[[ "$(scripts/ui run 'yabai -m query --windows --window | jq -c "[.id,.frame]"')" == "$calculator" ]] || fail "fn+f changed Calculator"
[[ "$(scripts/ui run 'yabai -m query --spaces | jq -c "[.[].uuid]"')" == "$spaces" ]] || fail "fn+f on Calculator changed the spaces"
echo "ok fn+f on Calculator -> refused, nothing changed"

scripts/ui run 'open -a TextEdit'
focused TextEdit
stolen="$(logged autofocus:)"
for round in 1 2 3; do
  press enters
  on_screen true "fn+f did not enter fullscreen (round $round)"
  [[ "$round" != 1 ]] || scripts/ui snap native-fullscreen-on >/dev/null
  press leaves
  on_screen false "fn+f did not leave fullscreen (round $round)"
done
[[ "$(logged autofocus:)" == "$stolen" ]] || fail "spacesd gave the focus to Calculator while TextEdit went fullscreen"
echo "ok fn+f on TextEdit -> into fullscreen and back three times, focus kept"

scripts/ui key shift+alt+f
scripts/ui until 'out="$(spacesd -m status)" && grep -q "theater=1" <<<"$out"' >/dev/null || fail "Theater mode is not on"
press enters
on_screen true "fn+f in Theater mode did not enter fullscreen"
scripts/ui until 'out="$(spacesd -m status)" && grep -q "theater=0" <<<"$out"' >/dev/null || fail "Theater mode outlived fullscreen"
reply="$(scripts/ui spacesd theater || true)"
[[ "$reply" == "err: the space is in native fullscreen" ]] || fail "theater in fullscreen: $reply"
press leaves
on_screen false "TextEdit did not come back from Theater mode's fullscreen"
echo "ok fn+f in Theater mode -> Theater mode ends, fullscreen on, and back"

scripts/ui key shift+alt+p
scripts/ui until 'out="$(spacesd -m status)" && grep -q "pinned=1" <<<"$out"' >/dev/null || fail "TextEdit is not pinned"
press "is pinned, unpin it first"
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .\"sub-layer\" == \"above\" and .\"is-sticky\")" && out="$(spacesd -m status)" && grep -q "pinned=1" <<<"$out"' >/dev/null || fail "fn+f changed the pin"
scripts/ui key shift+alt+p
scripts/ui until 'out="$(spacesd -m status)" && grep -q "pinned=0" <<<"$out"' >/dev/null || fail "TextEdit is still pinned"
echo "ok fn+f on a pinned window -> refused, still pinned"
