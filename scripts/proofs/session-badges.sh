#!/usr/bin/env bash
# session-status.json waiting/unread/running/background states and multi-state stacking update space items via kqueue.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

cleanup() {
  scripts/ui run 'rm -f ~/.config/claude-code-manager/session-status.json ~/.config/claude-code-manager/session-status.json.tmp /tmp/ccm-badge-*.txt' >/dev/null 2>&1 || true
  scripts/ui run 'killall TextEdit >/dev/null 2>&1 || true' >/dev/null 2>&1 || true
}
trap cleanup EXIT

# Ensure 6 spaces exist (1 pinned + 5 general spaces 2..6).
scripts/ui run 'while [ "$(yabai -m query --spaces | jq length)" -lt 6 ]; do yabai -m space --create || exit 1; done'
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null

# Open 5 TextEdit document windows (without osascript Automation prompts) and place one on each general space 2..6.
scripts/ui run 'killall TextEdit >/dev/null 2>&1 || true; for n in 1 2 3 4 5; do printf "space %s\n" "$n" >"/tmp/ccm-badge-$n.txt"; done; open -a TextEdit /tmp/ccm-badge-1.txt /tmp/ccm-badge-2.txt /tmp/ccm-badge-3.txt /tmp/ccm-badge-4.txt /tmp/ccm-badge-5.txt'
# By app: yabai can go on reporting an empty title for one of several windows opened at once.
scripts/ui until --timeout 60 'yabai -m query --windows | jq -e "[.[] | select(.app == \"TextEdit\")] | length == 5"' >/dev/null \
  || { echo "TextEdit did not open 5 windows: $(scripts/ui run 'yabai -m query --windows | jq -c "[.[] | {id, app, title, role, space, \"is-visible\"}]"')"; exit 1; }

WIDS=()
while IFS= read -r wid; do
  [[ -n "$wid" ]] && WIDS+=("$wid")
done < <(scripts/ui run 'yabai -m query --windows | jq -r ".[] | select(.app == \"TextEdit\") | .id"')
(( ${#WIDS[@]} == 5 )) || { echo "expected 5 TextEdit windows, got ${#WIDS[@]}"; exit 1; }

for idx in 0 1 2 3 4; do
  sp=$((idx + 2))
  scripts/ui run "yabai -m window ${WIDS[$idx]} --space $sp"
done
# Trigger a space switch so spacesd refreshes its window table before the status write.
scripts/ui key alt+2
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 3' >/dev/null
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null

# Write session-status.json atomically:
# space.2 (selected): waiting
# space.3: unread
# space.4: running
# space.5: background
# space.6: waiting + unread + running + background
scripts/ui run "mkdir -p ~/.config/claude-code-manager && cat >~/.config/claude-code-manager/session-status.json.tmp <<'EOF'
{
  \"version\": 1,
  \"updated\": 1800000000.0,
  \"sessions\": {
    \"s-wait\": {\"state\": \"waiting\", \"awaiting_input\": true, \"window\": ${WIDS[0]}},
    \"s-unread\": {\"state\": \"unread\", \"awaiting_input\": true, \"window\": ${WIDS[1]}},
    \"s-run\": {\"state\": \"running\", \"awaiting_input\": false, \"window\": ${WIDS[2]}},
    \"s-bg\": {\"state\": \"background\", \"background\": true, \"awaiting_input\": false, \"window\": ${WIDS[3]}},
    \"s-mix-w\": {\"state\": \"waiting\", \"awaiting_input\": true, \"window\": ${WIDS[4]}},
    \"s-mix-u\": {\"state\": \"unread\", \"background\": true, \"awaiting_input\": true, \"window\": ${WIDS[4]}},
    \"s-mix-r\": {\"state\": \"running\", \"awaiting_input\": false, \"window\": ${WIDS[4]}}
  }
}
EOF
mv ~/.config/claude-code-manager/session-status.json.tmp ~/.config/claude-code-manager/session-status.json"

# space.2 is selected + waiting -> yellow fill, dark base fg, alert glyph.
scripts/ui until 'sketchybar --query space.2 | jq -e ".geometry.background.color == \"0xfff9e2af\" and .icon.color == \"0xff1e1e2e\" and (.icon.value | contains(\"󰀨\"))"' >/dev/null \
  || { echo "space.2 waiting mismatch: $(scripts/ui bar --query space.2)"; exit 1; }
echo "ok space.2 selected waiting (yellow fill + alert)"

# space.3 is unselected + unread -> surface0 bg, blue fg, robot glyph.
scripts/ui until 'sketchybar --query space.3 | jq -e ".geometry.background.color == \"0xff313244\" and .icon.color == \"0xff89b4fa\" and (.icon.value | contains(\"󰚩\"))"' >/dev/null \
  || { echo "space.3 unread mismatch: $(scripts/ui bar --query space.3)"; exit 1; }
echo "ok space.3 unselected unread (blue + robot)"

# space.4 is unselected + running -> surface0 bg, green fg, no extra glyph.
scripts/ui until 'sketchybar --query space.4 | jq -e ".geometry.background.color == \"0xff313244\" and .icon.color == \"0xffa6e3a1\" and (.icon.value | contains(\"󰑐\") | not)"' >/dev/null \
  || { echo "space.4 running mismatch: $(scripts/ui bar --query space.4)"; exit 1; }
echo "ok space.4 unselected running (green, color-only)"

# space.5 is unselected + background -> surface0 bg, teal fg, cog glyph.
scripts/ui until 'sketchybar --query space.5 | jq -e ".geometry.background.color == \"0xff313244\" and .icon.color == \"0xff94e2d5\" and (.icon.value | contains(\"󰒓\"))"' >/dev/null \
  || { echo "space.5 background mismatch: $(scripts/ui bar --query space.5)"; exit 1; }
echo "ok space.5 unselected background (teal + cog)"

# space.6 has waiting + unread + running + background -> yellow fg, alert/robot/cog glyphs (no running indicator).
scripts/ui until 'sketchybar --query space.6 | jq -e ".icon.color == \"0xfff9e2af\" and .geometry.background.border_width == 0 and (.icon.value | contains(\"󰀨 󰚩 󰒓\")) and (.icon.value | contains(\"󰑐\") | not)"' >/dev/null \
  || { echo "space.6 stacked mismatch: $(scripts/ui bar --query space.6)"; exit 1; }
echo "ok space.6 multi-state stacked (yellow + alert/robot/cog, no running indicator)"

scripts/ui snap --bar session-badges-bar

# Running + unread on selected (space.2) and unselected (space.3) spaces shows unread blue + robot only (no running indicator or border).
scripts/ui run "cat >~/.config/claude-code-manager/session-status.json.tmp <<'EOF'
{
  \"version\": 1,
  \"updated\": 1800000001.0,
  \"sessions\": {
    \"s-sel-unread\": {\"state\": \"unread\", \"awaiting_input\": true, \"window\": ${WIDS[0]}},
    \"s-sel-run\": {\"state\": \"running\", \"awaiting_input\": false, \"window\": ${WIDS[0]}},
    \"s-unread\": {\"state\": \"unread\", \"awaiting_input\": true, \"window\": ${WIDS[1]}},
    \"s-run\": {\"state\": \"running\", \"awaiting_input\": false, \"window\": ${WIDS[1]}}
  }
}
EOF
mv ~/.config/claude-code-manager/session-status.json.tmp ~/.config/claude-code-manager/session-status.json"
scripts/ui until 'sketchybar --query space.2 | jq -e ".geometry.background.color == \"0xff89b4fa\" and .geometry.background.border_width == 0 and .icon.color == \"0xff1e1e2e\" and (.icon.value | contains(\"󰚩\")) and (.icon.value | contains(\"󰑐\") | not)"' >/dev/null \
  || { echo "space.2 running+unread mismatch: $(scripts/ui bar --query space.2)"; exit 1; }
scripts/ui until 'sketchybar --query space.3 | jq -e ".geometry.background.color == \"0xff313244\" and .geometry.background.border_width == 0 and .icon.color == \"0xff89b4fa\" and (.icon.value | contains(\"󰚩\")) and (.icon.value | contains(\"󰑐\") | not)"' >/dev/null \
  || { echo "space.3 running+unread mismatch: $(scripts/ui bar --query space.3)"; exit 1; }
echo "ok space.2/space.3 running + unread (blue + robot, running hidden)"
scripts/ui snap --bar session-badges-running-unread-bar

# Rapid burst of atomic renames ending in all-idle must clear every badge (never leave unread/background stuck).
scripts/ui run "for i in 1 2 3 4 5 6 7 8 9 10; do
  printf '{\"version\":1,\"updated\":18000000%02d.0,\"sessions\":{\"s-unread\":{\"state\":\"unread\",\"window\":%s}}}' \"\$i\" \"${WIDS[1]}\" >~/.config/claude-code-manager/session-status.json.tmp
  mv ~/.config/claude-code-manager/session-status.json.tmp ~/.config/claude-code-manager/session-status.json
done
printf '{\"version\":1,\"updated\":1800000100.0,\"sessions\":{\"s-unread\":{\"state\":\"idle\",\"window\":%s}}}' \"${WIDS[1]}\" >~/.config/claude-code-manager/session-status.json.tmp
mv ~/.config/claude-code-manager/session-status.json.tmp ~/.config/claude-code-manager/session-status.json"

scripts/ui until 'sketchybar --query space.3 | jq -e ".icon.color == \"0xffcdd6f4\" and (.icon.value | contains(\"󰚩\") | not)"' >/dev/null \
  || { echo "space.3 stuck after atomic rename burst: $(scripts/ui bar --query space.3)"; exit 1; }
echo "ok space.3 cleared after rapid atomic rename burst"

# A changed session_status_file takes over on repaint, which make apply runs, and its later writes reach the bar.
scripts/ui run "printf '{\"sessions\":{\"s\":{\"state\":\"unread\",\"window\":%s}}}' \"${WIDS[1]}\" >/tmp/ccm-badge-status.txt
echo '{\"session_status_file\": \"/tmp/ccm-badge-status.txt\"}' >~/.config/kuukan/config.json"
scripts/ui spacesd repaint >/dev/null
scripts/ui until 'sketchybar --query space.3 | jq -e ".icon.value | contains(\"󰚩\")"' >/dev/null \
  || { echo "space.3 does not show the new status file: $(scripts/ui bar --query space.3)"; exit 1; }
scripts/ui run 'echo "{}" >/tmp/ccm-badge-status.txt'
scripts/ui until 'sketchybar --query space.3 | jq -e ".icon.value | contains(\"󰚩\") | not"' >/dev/null \
  || { echo "space.3 missed a write to the new status file: $(scripts/ui bar --query space.3)"; exit 1; }
echo "ok session_status_file changes on repaint"
