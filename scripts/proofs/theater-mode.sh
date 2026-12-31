#!/usr/bin/env bash
# Theater mode (shift+alt+f): maximizes and centers the focused window below SketchyBar over a
# per-Space black click-absorbing backdrop behind all windows, hiding non-essential bar widgets
# until manually toggled off.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

win() { scripts/ui run "yabai -m query --windows | jq -rc '.[] | select(.app == \"$1\") | $2'"; }
wait_theater() { scripts/ui until "out=\$(~/.config/kuukan/spacesd/bin/spacesd -m status) && grep -q -- 'theater=$1' <<<\"\$out\""; }

pixel_is_black() {
  local png="$1" x="$2" y="$3" bmp
  bmp="${png%.png}.bmp"
  sips -s format bmp "$png" --out "$bmp" >/dev/null
  python3 - "$bmp" "$x" "$y" <<'PY'
import struct, sys
path, x, y = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
data = open(path, "rb").read()
off = struct.unpack_from("<I", data, 10)[0]
w, h = struct.unpack_from("<ii", data, 18)
bpp = struct.unpack_from("<H", data, 28)[0] // 8
row = ((w * bpp + 3) // 4) * 4
# Retina snaps are 2x logical points; scale logical coords into image space.
px = min(w - 1, max(0, x * (2 if w >= 2000 else 1)))
py = min(abs(h) - 1, max(0, y * (2 if w >= 2000 else 1)))
r_idx = (abs(h) - 1 - py) if h > 0 else py
p = off + r_idx * row + px * bpp
b, g, r = data[p], data[p + 1], data[p + 2]
sys.exit(0 if (r == 0 and g == 0 and b == 0) else 1)
PY
  local rc=$?
  rm -f "$bmp"
  return "$rc"
}

scripts/ui run 'while [ "$(yabai -m query --spaces | jq length)" -lt 3 ]; do yabai -m space --create || exit 1; done'
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2'

# 1. Maximize below SketchyBar, black backdrop behind bar, minimal SketchyBar items.
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .space == 2 and .\"has-focus\")"' >/dev/null
scripts/ui run 'yabai -m window --move abs:120:140; yabai -m window --resize abs:600:400'
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .frame.x == 120 and .frame.y == 140 and .frame.w == 600 and .frame.h == 400)"' >/dev/null

scripts/ui key shift+alt+f
wait_theater 1
scripts/ui until 'yabai -m query --windows | jq -e --argjson d "$(yabai -m query --displays --display)" "any(.[]; .app == \"TextEdit\" and .frame.x == \$d.frame.x and .frame.y == \$d.frame.y + 39 and .frame.w == \$d.frame.w and .frame.h == \$d.frame.h - 39)"' >/dev/null \
  || { echo "theater ON: TextEdit frame is $(win TextEdit '.frame')"; exit 1; }
echo "ok shift+alt+f -> TextEdit maximized below bar"

for item in space.2 app.Slack app.Discord app.Beeper apps_bracket clock; do
  scripts/ui until "sketchybar --query '$item' | jq -e '.geometry.drawing == \"on\"'" >/dev/null \
    || { echo "expected kept item $item to stay drawing=on"; exit 1; }
done
for item in battery volume status_bracket cpu_percent ram_percent cpu_bracket spacer.notch_gap theme theme_bracket spacer.theme_okiro okiro okiro_bracket spacer.okiro_todo todo.personal todo.work todo_bracket media.spacer; do
  scripts/ui until "sketchybar --query '$item' | jq -e '.geometry.drawing == \"off\"'" >/dev/null \
    || { echo "expected hidden item $item to be drawing=off"; exit 1; }
done
# Simulate an in-flight media_ctrl.sh completing right after Theater mode turns on: setting
# drawing=on must not render media.anchor on display-1 while Theater mode is active.
scripts/ui run 'sketchybar --set media.anchor drawing=on label="Simulated playing"'
scripts/ui until 'sketchybar --query media.anchor | jq -e ".geometry.associated_display_mask == 1 and .bounding_rects[\"display-1\"].origin[0] == -9999"' >/dev/null \
  || { echo "in-flight media_ctrl.sh surfaced media.anchor in Theater mode: $(scripts/ui bar --query media.anchor)"; exit 1; }
echo "ok bar shows only spaces, pinned apps, and clock (even with in-flight media update)"

shot_on="$(scripts/ui snap theater-proof-on)"
pixel_is_black "$shot_on" 400 18 || { echo "expected pure black behind bar in $shot_on"; exit 1; }
echo "ok backdrop blacks out strip behind transparent bar"

# 2. Toggle OFF restores saved frame and full bar.
scripts/ui key shift+alt+f
wait_theater 0
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"TextEdit\" and .frame.x == 120 and .frame.y == 140 and .frame.w == 600 and .frame.h == 400)"' >/dev/null \
  || { echo "theater OFF: TextEdit frame is $(win TextEdit '.frame')"; exit 1; }
scripts/ui until 'sketchybar --query cpu_percent | jq -e ".geometry.drawing == \"on\""' >/dev/null
scripts/ui until 'sketchybar --query media.anchor | jq -e ".geometry.associated_display_mask == 0 and .scripting.updates == \"on\""' >/dev/null \
  || { echo "theater OFF did not restore media.anchor display/updates"; exit 1; }
for item in spacer.notch_gap theme theme_bracket spacer.theme_okiro okiro okiro_bracket spacer.okiro_todo todo_bracket; do
  scripts/ui until "sketchybar --query '$item' | jq -e '.geometry.drawing == \"on\"'" >/dev/null \
    || { echo "theater OFF did not restore $item"; exit 1; }
done
echo "ok shift+alt+f off -> frame and bar restored"

# 3. Fixed-size window (Calculator) centers in usable rect; black margin absorbs clicks without defocusing.
scripts/ui run 'open -a Calculator'
scripts/ui until --timeout 30 'yabai -m query --windows | jq -e "any(.[]; .app == \"Calculator\" and .space == 2 and .\"has-focus\")"' >/dev/null
scripts/ui key shift+alt+f
wait_theater 1
scripts/ui until 'yabai -m query --windows | jq -e --argjson d "$(yabai -m query --displays --display)" "any(.[]; .app == \"Calculator\" and ((.frame.x - (\$d.frame.x + (\$d.frame.w - .frame.w) / 2)) | fabs <= 1) and ((.frame.y - (\$d.frame.y + 39 + (\$d.frame.h - 39 - .frame.h) / 2)) | fabs <= 1))"' >/dev/null \
  || { echo "theater ON: Calculator not centered: $(win Calculator '.frame')"; exit 1; }
shot_centered="$(scripts/ui snap theater-proof-centered)"
pixel_is_black "$shot_centered" 40 400 || { echo "expected pure black margin at (40,400) in $shot_centered"; exit 1; }

scripts/ui click 40 400
scripts/ui until 'yabai -m query --windows | jq -e "any(.[]; .app == \"Calculator\" and .\"has-focus\")"' >/dev/null \
  || { echo "clicking black backdrop stole focus from Calculator"; exit 1; }
echo "ok clamped window centered and backdrop absorbs clicks without defocusing"

# 4. Per-Space isolation across space switches.
scripts/ui key alt+2
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 3'
scripts/ui until 'sketchybar --query cpu_percent | jq -e ".geometry.drawing == \"on\""' >/dev/null
shot_s3="$(scripts/ui snap theater-proof-space3)"
if pixel_is_black "$shot_s3" 400 18; then
  echo "expected normal wallpaper on space 3 in $shot_s3"
  exit 1
fi
echo "ok space 3 keeps normal wallpaper and full bar"

scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2'
scripts/ui until 'sketchybar --query cpu_percent | jq -e ".geometry.drawing == \"off\""' >/dev/null
echo "ok returning to space 2 keeps theater mode active"

# 5. Manual exit only: closing windows keeps theater active until toggled off.
scripts/ui run 'pkill -x Calculator; pkill -x TextEdit'
scripts/ui until 'test "$(yabai -m query --windows | jq length)" = 0'
status_out="$(scripts/ui spacesd status)"
grep -q -- "theater=1" <<<"$status_out" || { echo "expected theater=1 after closing windows: $status_out"; exit 1; }
scripts/ui until 'sketchybar --query cpu_percent | jq -e ".geometry.drawing == \"off\""' >/dev/null
echo "ok theater stays active after closing windows"

scripts/ui key shift+alt+f
wait_theater 0
scripts/ui until 'sketchybar --query cpu_percent | jq -e ".geometry.drawing == \"on\""' >/dev/null
echo "ok manual toggle off restores normal space"

# 6. A spacesd restarted alone, as a deploy does, shows what the last one hid.
scripts/ui key shift+alt+f
wait_theater 1
scripts/ui until 'sketchybar --query cpu_percent | jq -e ".geometry.drawing == \"off\""' >/dev/null
scripts/ui run 'pkill -x spacesd; while pgrep -x spacesd >/dev/null; do :; done; nohup ~/.config/kuukan/spacesd/bin/spacesd >~/agent-logs/spacesd.log 2>&1 &'
wait_theater 0
scripts/ui until 'sketchybar --query cpu_percent | jq -e ".geometry.drawing == \"on\""' >/dev/null \
  || { echo "widgets still hidden after spacesd restarted: $(scripts/ui bar --query cpu_percent)"; exit 1; }
echo "ok spacesd restart in theater mode shows the widgets again"

# 7. Space 1, whose UUID macOS leaves empty.
scripts/ui key alt+g
scripts/ui until 'test "$(yabai -m query --spaces --space | jq -r "\"\(.index) \(.uuid)\"")" = "1 "' >/dev/null \
  || { echo "expected space 1 without a UUID: $(scripts/ui yabai query --spaces --space)"; exit 1; }
scripts/ui key shift+alt+f
wait_theater 1
scripts/ui key shift+alt+f
wait_theater 0
echo "ok theater works on space 1"
