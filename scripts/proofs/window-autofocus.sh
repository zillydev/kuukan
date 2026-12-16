#!/usr/bin/env bash
# Closing or minimizing the frontmost app's last window on the active Space (while the app keeps
# running, e.g. with another window on another Space) auto-focuses the topmost remaining visible
# normal window on that Space without switching Spaces, ignoring minimized windows and Theater
# backdrops.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"

scripts/ui run 'while [ "$(yabai -m query --spaces | jq length)" -lt 3 ]; do yabai -m space --create || exit 1; done'
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null

# 1. TextEdit and Terminal each have a window on Space 2 and on Space 3; make TextEdit's Space 3
#    window its MRU window so a plain app activation would have jumped Spaces.
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 2 and .\"has-focus\")"' >/dev/null
scripts/ui key cmd+n
scripts/ui until 'test "$(yabai -m query --windows | jq "[.[] | select(.app == \"TextEdit\")] | length")" -ge 2' >/dev/null
scripts/ui run 'ids=($(yabai -m query --windows | jq -r ".[] | select(.app == \"TextEdit\") | .id")); for ((i=1; i<${#ids[@]}; i++)); do yabai -m window "${ids[$i]}" --space 3; done'
te2_wid="$(scripts/ui run 'yabai -m query --windows | jq -r "[.[] | select(.app == \"TextEdit\" and .space == 2)][0].id"')"

scripts/ui run 'open -a Terminal'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"Terminal\" and .space == 2 and .\"has-focus\")"' >/dev/null
scripts/ui key cmd+n
scripts/ui until 'test "$(yabai -m query --windows | jq "[.[] | select(.app == \"Terminal\")] | length")" -ge 2' >/dev/null
scripts/ui run 'ids=($(yabai -m query --windows | jq -r ".[] | select(.app == \"Terminal\") | .id")); for ((i=1; i<${#ids[@]}; i++)); do yabai -m window "${ids[$i]}" --space 3; done'

# Focus TextEdit on Space 3 so its MRU window is on Space 3, then return to Space 2.
scripts/ui key alt+2
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 3' >/dev/null
scripts/ui run 'for tid in $(yabai -m query --windows | jq -r ".[] | select(.app == \"Terminal\" and .space == 3) | .id"); do yabai -m window "$tid" --move abs:850:100; done'
te3_xy="$(scripts/ui run 'yabai -m query --windows | jq -r "[.[] | select(.app == \"TextEdit\" and .space == 3)][0] | \"\((.frame.x + 120) | floor) \((.frame.y + 120) | floor)\""')"
read -r te3_x te3_y <<<"$te3_xy"
scripts/ui click "$te3_x" "$te3_y"
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 3 and .\"has-focus\")"' >/dev/null

scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null
term2_xy="$(scripts/ui run 'yabai -m query --windows | jq -r "[.[] | select(.app == \"Terminal\" and .space == 2)][0] | \"\((.frame.x + 120) | floor) \((.frame.y + 120) | floor)\""')"
read -r term2_x term2_y <<<"$term2_xy"
scripts/ui click "$term2_x" "$term2_y"
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"Terminal\" and .space == 2 and .\"has-focus\")"' >/dev/null

scripts/ui key cmd+w
scripts/ui until --timeout 5 "yabai -m query --windows | jq -e 'any(.[]; .id == $te2_wid and .space == 2 and .\"has-focus\")'" >/dev/null \
  || { echo "cmd+w did not auto-focus TextEdit $te2_wid on Space 2: $(scripts/ui run 'yabai -m query --windows | jq -c ".[] | {id,app,space,focus:.\"has-focus\"}"'); $(scripts/ui logs spacesd 15)"; exit 1; }
test "$(scripts/ui run 'yabai -m query --spaces --space | jq .index')" = 2 \
  || { echo "unexpected space switch after cmd+w"; exit 1; }
logs="$(scripts/ui logs spacesd 20)"
grep -q -- "autofocus:.*-> wid=$te2_wid " <<<"$logs" \
  || { echo "expected spacesd autofocus log for wid=$te2_wid: $logs"; exit 1; }
echo "ok cmd+w -> auto-focused TextEdit wid=$te2_wid on Space 2 without Space switch"

# 2. Chromium (Edge) close on Space 2 auto-focuses TextEdit without switching Spaces.
scripts/ui run 'open -na "Microsoft Edge" --args --new-window about:blank'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"Microsoft Edge\" and .space == 2 and .\"has-focus\")"' >/dev/null
scripts/ui key cmd+n
scripts/ui until 'test "$(yabai -m query --windows | jq "[.[] | select(.app == \"Microsoft Edge\")] | length")" -ge 2' >/dev/null
scripts/ui run 'ids=($(yabai -m query --windows | jq -r ".[] | select(.app == \"Microsoft Edge\") | .id")); for ((i=1; i<${#ids[@]}; i++)); do yabai -m window "${ids[$i]}" --space 3; done'
scripts/ui key cmd+w
scripts/ui until --timeout 5 "yabai -m query --windows | jq -e 'any(.[]; .id == $te2_wid and .space == 2 and .\"has-focus\")'" >/dev/null \
  || { echo "Edge cmd+w did not auto-focus TextEdit $te2_wid: $(scripts/ui logs spacesd 15)"; exit 1; }
scripts/ui run 'pkill -x "Microsoft Edge" 2>/dev/null || true'
scripts/ui until 'test "$(yabai -m query --windows | jq "[.[] | select(.app == \"Microsoft Edge\")] | length")" = 0' >/dev/null
echo "ok Edge cmd+w -> auto-focused TextEdit wid=$te2_wid on Space 2"

# 3. Minimizing (cmd+m) Terminal's last window on Space 2 also auto-focuses TextEdit.
scripts/ui key alt+2
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 3' >/dev/null
scripts/ui run 'for tid in $(yabai -m query --windows | jq -r ".[] | select(.app == \"Terminal\" and .space == 3) | .id"); do yabai -m window "$tid" --move abs:850:100; done'
scripts/ui click 950 200
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"Terminal\" and .space == 3 and .\"has-focus\")"' >/dev/null
scripts/ui key cmd+n
scripts/ui until 'test "$(yabai -m query --windows | jq "[.[] | select(.app == \"Terminal\")] | length")" -ge 2' >/dev/null
term_new="$(scripts/ui run 'yabai -m query --windows --window | jq -r .id')"
scripts/ui run "yabai -m window $term_new --space 2"
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null
scripts/ui until "yabai -m query --windows | jq -e 'any(.[]; .id == $term_new and .space == 2 and .\"has-focus\")'" >/dev/null

scripts/ui key cmd+m
scripts/ui until --timeout 5 "yabai -m query --windows | jq -e 'any(.[]; .id == $te2_wid and .space == 2 and .\"has-focus\")'" >/dev/null \
  || { echo "cmd+m did not auto-focus TextEdit $te2_wid on Space 2: $(scripts/ui logs spacesd 15)"; exit 1; }
scripts/ui until "yabai -m query --windows | jq -e 'any(.[]; .id == $term_new and .\"is-minimized\")'" >/dev/null
echo "ok cmd+m -> auto-focused TextEdit wid=$te2_wid on Space 2"

# 4. Theater backdrop + empty space guard: closing the last visible window leaves space 2 empty
#    and does not focus the backdrop or unminimize Terminal.
scripts/ui key shift+alt+f
scripts/ui until 'out=$(~/.config/kuukan/spacesd/bin/spacesd -m status) && grep -q -- "theater=1" <<<"$out"' >/dev/null
scripts/ui key cmd+w
scripts/ui until "yabai -m query --windows | jq -e 'all(.[]; .id != $te2_wid)'" >/dev/null
test "$(scripts/ui run 'yabai -m query --spaces --space | jq .index')" = 2 \
  || { echo "unexpected space switch when closing last window in theater mode"; exit 1; }
scripts/ui until "yabai -m query --windows | jq -e 'any(.[]; .id == $term_new and .\"is-minimized\")'" >/dev/null
scripts/ui key shift+alt+f
scripts/ui until 'out=$(~/.config/kuukan/spacesd/bin/spacesd -m status) && grep -q -- "theater=0" <<<"$out"' >/dev/null
# Close all TextEdit documents cleanly so TextEdit does not restore multiple windows in later proofs.
scripts/ui key alt+2
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 3' >/dev/null
scripts/ui run 'open -a TextEdit'
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .\"has-focus\")"' >/dev/null
scripts/ui key alt+cmd+w
scripts/ui until 'test "$(yabai -m query --windows | jq "[.[] | select(.app == \"TextEdit\")] | length")" = 0' >/dev/null
scripts/ui key cmd+q
scripts/ui run 'open -a Terminal'
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"Terminal\" and .\"has-focus\")"' >/dev/null
scripts/ui key alt+cmd+w
scripts/ui until 'test "$(yabai -m query --windows | jq "[.[] | select(.app == \"Terminal\")] | length")" = 0' >/dev/null
scripts/ui key cmd+q
echo "ok theater backdrop and empty-space guards held"
