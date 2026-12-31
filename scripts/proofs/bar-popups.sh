#!/usr/bin/env bash
# Clicking a todo widget opens its popup with the fixture checklist's open items and none of the done
# ones, tasks of any length and script stay inside the popup, and clicking the clock opens this month's calendar.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

open_popup() {
  scripts/ui bar-click "$1"
  scripts/ui until "sketchybar --query $1 | jq -e '.popup.drawing == \"on\"'" >/dev/null || { echo "$1: the popup did not open"; exit 1; }
}
todos() { # item, fixture checklist
  local shown line
  open_popup "$1"
  shown="$(scripts/ui run "for i in 0 1 2 3 4 5 6 7 8 9; do sketchybar --query $1.item.\$i | jq -r 'select(.geometry.drawing == \"on\") | .label.value'; done")"
  while IFS= read -r line; do
    grep -qxF "$line" <<<"$shown" || { echo "$1: \"$line\" is not in the popup, which shows: $(tr '\n' '|' <<<"$shown")"; exit 1; }
  done < <(sed -n 's/^- \[ \] //p' "$2")
  while IFS= read -r line; do
    if grep -qxF "$line" <<<"$shown"; then echo "$1: the done item \"$line\" is in the popup"; exit 1; fi
  done < <(sed -n 's/^- \[x\] //p' "$2")
  echo "ok $1 shows $(grep -c . <<<"$shown") open items"
}
# An item's rect spans its right padding, so a rect inside the frame leaves that padding clear.
inside() { # item
  local rects over
  rects="$(scripts/ui run "sketchybar --query $1 | jq -r '.popup.items[]' | while read -r i; do sketchybar --query \"\$i\"; done" | jq -s 'map(select(.geometry.drawing == "on")
    | {name, pad: .label.padding_right, right: (.bounding_rects | to_entries[0].value | .origin[0] + .size[0])})')"
  over="$(jq -r --arg frame "$1.popup_frame" '(first(.[] | select(.name == $frame).right | numbers) // error("no \($frame) rect")) as $edge | .[]
    | select(.name != $frame and ((.right | type) != "number" or .right > $edge or .pad < 12)) | "\(.name) ends at \(.right) of \($edge), padding \(.pad)"' <<<"$rects")"
  [[ "$(jq length <<<"$rects")" -gt 2 && -z "$over" ]] || { echo "$1: rows leave the popup or its right padding: ${over:-no rows found}"; exit 1; }
  echo "ok $1 keeps $(jq 'length - 1' <<<"$rects") rows inside the popup"
}
todos todo.work "fixtures/obsidian/Work/Todos.md"
inside todo.work
scripts/ui snap --bar proof-popup-todo
todos todo.personal "fixtures/obsidian/Personal/Todos.md"
inside todo.personal

# The next sync puts the fixture back.
scripts/ui run "cat >~/Obsidian/Work/Todos.md <<'EOF'
## Doing
- [ ] Fixture: a work task whose title is eighty characters long, so it will never fit
- [ ] Fixture: forty-five characters fit in a popup
- [ ] $(printf '漢%.0s' {1..40})
## To-do
- [ ] $(printf '🚀%.0s' {1..40})
- [ ] Fixture: 仕事のタスク 🚀 mixed with English words and more 漢字漢字漢字
EOF"
open_popup todo.work
scripts/ui until "for i in 0 2 5 6; do sketchybar --query todo.work.item.\$i | jq -e '.geometry.drawing == \"on\" and (.label.value | endswith(\"…\"))' || return 1; done" >/dev/null || { echo "todo.work: a task too long for the popup does not end in an ellipsis"; exit 1; }
inside todo.work
scripts/ui snap --bar proof-popup-todo-long

open_popup clock
scripts/ui until 'test "$(sketchybar --query cal.0 | jq -r .label.value)" = "$(date "+%B %Y")"' || { echo "clock: the calendar is not this month's"; exit 1; }
echo "ok clock shows this month"
scripts/ui snap --bar proof-popup-clock
