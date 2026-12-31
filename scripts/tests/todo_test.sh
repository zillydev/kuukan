#!/usr/bin/env bash
# The todo plugin shortens a task to the popup's label width, counting CJK and emoji wider than Latin text.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0

mkdir "$T/bin"
printf '#!/bin/sh\nprintf "%%s\\n" "$@" >"$CALLS"\n' >"$T/bin/sketchybar"
chmod +x "$T/bin/sketchybar"

times() { local out="" i; for ((i = 0; i < $2; i++)); do out+="$1"; done; printf '%s' "$out"; }
# label NAME TASK WANT [CHARS]: the plugin given TASK and CHARS of room (45; "" passes none) labels its row WANT.
label() {
  local got
  printf '## Doing\n- [ ] %s\n' "$2" >"$T/todos.md"
  # shellcheck disable=SC2086  # an empty budget must pass no argument
  CALLS="$T/calls" NAME=todo.x SENDER="" PATH="$T/bin:$PATH" bash "$ROOT/sketchybar/plugins/todo.sh" "$T/todos.md" ${4-45}
  got="$(sed -n 's/^label=//p' "$T/calls" | head -1)"
  if [[ "$got" == "$3" ]]; then printf 'ok    %s\n' "$1"; else printf 'FAIL  %s: got "%s", want "%s"\n' "$1" "$got" "$3"; bad=1; fi
}

label "45 characters fit" "$(times M 45)" "$(times M 45)"
label "the 46th ends the label in an ellipsis" "$(times M 46)" "$(times M 44)…"
label "no space before the ellipsis" "$(times M 43) $(times M 40)" "$(times M 43)…"
label "accented and Vietnamese letters are one character wide" "$(times éế 22)" "$(times éế 22)"
label "26 kanji fit" "$(times 漢 26)" "$(times 漢 26)"
label "the 27th kanji does not" "$(times 漢 27)" "$(times 漢 25)…"
label "emoji are the widest" "$(times 🚀 20)" "$(times 🚀 19)…"
label "a link counts as its text" "[$(times M 45)](https://example.com/$(times x 60))" "$(times M 45)"
label "no budget keeps the task whole" "$(times M 60)" "$(times M 60)" ""
label "a tab counts as one space" "$(printf 'A\t%.0s' {1..30})B" "$(times 'A ' 21)A…"

exit $bad
