#!/usr/bin/env bash
# Unplugging the second display folds a mirror's window onto its own space, and leaves a window that was dragged off the
# mirror, or moved off it by a program, where it was put.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

LOG='tr -d "\0" <~/agent-logs/spacesd.log'
WINDOW='yabai -m query --windows | jq "first(.[] | select(.app == \"TextEdit\"))"'
# Where the window server draws TextEdit. Show Desktop pushes it aside without yabai noticing.
DRAWN='osascript -l JavaScript -e "ObjC.import(\"CoreGraphics\"); ObjC.deepUnwrap(ObjC.castRefToObject(\$.CGWindowListCopyWindowInfo(1, 0))).filter(w => w.kCGWindowOwnerName == \"TextEdit\" && w.kCGWindowLayer == 0).map(w => [w.kCGWindowBounds.X, w.kCGWindowBounds.Y].join()).join(\" \")"'
state() { scripts/ui run "$WINDOW | jq -c '[.space, .display, .frame]'; $LOG | tail -12"; }
in_log() { scripts/ui until --timeout "${3:-10}" "test \"\$($LOG | grep -c '$1')\" -ge $2" >/dev/null || { echo "spacesd did not log '$1' $2 times: $(state)"; exit 1; }; }
count() { scripts/ui run "$LOG | grep -c '$1' || true"; }
# noted N: spacesd's last note since the display was attached has N windows on it. Its copy is what an unplug acts on.
noted() {
  scripts/ui until --timeout 10 "$LOG | awk '/full resync .mirror disconnect/ { n = \"\" } /windows on display 2/ { n = \$6 } END { exit n != \"$1\" }'" >/dev/null \
    || { echo "spacesd did not note $1 windows on display 2: $(state)"; exit 1; }
}
on_space() { scripts/ui until "$WINDOW | jq -e '.space == $1'" >/dev/null || { echo "$2: $(state)"; exit 1; }; }

# with_window_on_mirror: attaches the display and puts TextEdit on the mirror of space 2, at 1800,200.
with_window_on_mirror() {
  local n
  n="$(count 'mirror connect: complete')"
  scripts/ui run 'nohup virtualdisplay 1920 1080 >/tmp/virtualdisplay.log 2>&1 &'
  in_log 'mirror connect: complete' $((n + 1)) 25
  scripts/ui run "w=\$($WINDOW | jq .id); yabai -m window \$w --space 3; yabai -m window --focus \$w; yabai -m window \$w --move abs:1800:200"
  scripts/ui until "$WINDOW | jq -e '.space == 3 and .frame.x == 1800 and .frame.y == 200'" >/dev/null || { echo "TextEdit is not on the mirror: $(state)"; exit 1; }
  noted 1
}
unplug() {
  local n
  n="$(count 'full resync (mirror disconnect)')"
  scripts/ui run 'pkill -x virtualdisplay'
  in_log 'full resync (mirror disconnect)' $((n + 1))
}

trap 'scripts/ui run "pkill -x virtualdisplay" >/dev/null || true' EXIT
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 "$WINDOW | jq -e .id" >/dev/null

with_window_on_mirror
unplug
on_space 2 "unplugging did not fold the mirror's window onto space 2"
echo "ok a mirror's window folds onto its space"

with_window_on_mirror
scripts/ui spacesd focus 1 >/dev/null
scripts/ui until "yabai -m query --spaces | jq -e 'any(.[]; .index == 1 and .\"is-visible\")'" >/dev/null || { echo "space 1 is not showing, so the drag has nowhere to drop: $(state)"; exit 1; }
scripts/ui until "test \"\$($DRAWN)\" = 1800,200" >/dev/null || { echo "TextEdit is drawn at $(scripts/ui run "$DRAWN"), not under the drag: $(state)"; exit 1; }
scripts/ui drag 2050 212 700 300
on_space 1 "the drag did not put TextEdit on space 1"
noted 0
unplug
on_space 1 "unplugging took a dragged window off space 1"
echo "ok a window dragged to space 1 stays there"

with_window_on_mirror
# No space event follows this one, so only the 5 s sweep sees it.
scripts/ui run "yabai -m window \$($WINDOW | jq .id) --space 1"
noted 0
unplug
on_space 1 "unplugging took a window that a program moved off space 1"
echo "ok a window moved by a program stays there"
