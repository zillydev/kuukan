#!/usr/bin/env bash
# User config (~/.config/kuukan/config.json) overrides bar widgets, pinned apps, space colours, and hotkeys.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

scripts/ui run 'cat >~/.config/kuukan/config.json <<'\''EOF'\''
{
  "bar": {
    "colors": {
      "mauve": "0xff89b4fa"
    }
  },
  "pinned_apps": [
    { "id": "Notes", "app": "Notes", "icon": "󰠮", "bar": true, "hotkey": "alt - n" }
  ],
  "widgets": {
    "clock": false,
    "cpu_ram": { "enabled": false },
    "todos": [
      { "id": "todo.custom", "icon": "󰄱", "file": "~/Obsidian/Personal/Todos.md" }
    ]
  },
  "hotkeys": {
    "focus_pinned": "alt - p",
    "create_space": ""
  }
}
EOF'

scripts/agent-app.sh sync

# Disabled widget is absent; custom pinned app and custom todo widget are drawn.
if scripts/ui bar --query cpu_percent >/dev/null 2>&1; then
  echo "cpu_percent still present when widgets.cpu_ram.enabled=false"
  exit 1
fi
echo "ok cpu_ram disabled"

# "clock" should be an object: that value alone is left out, and named.
scripts/ui bar --query clock >/dev/null || { echo "clock missing"; exit 1; }
logs="$(scripts/ui logs sketchybar 20)"
grep -q 'ignoring widgets.clock in' <<<"$logs" || { echo "the bar's log does not name widgets.clock: $logs"; exit 1; }
echo "ok an unusable value is left out and the others apply"

for item in app.Notes todo.custom; do
  out="$(scripts/ui bar --query "$item")"
  grep -q '"drawing": "on"' <<<"$out" || { echo "custom item $item missing"; exit 1; }
  echo "ok $item drawn"
done
if scripts/ui bar --query app.Slack >/dev/null 2>&1; then
  echo "default app.Slack still present after pinned_apps override"
  exit 1
fi
echo "ok default pinned_apps replaced"

# Focus space 2 (alt+1): spacesd highlights it with the custom bar.colors.mauve colour.
scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2' >/dev/null
scripts/ui until 'sketchybar --query space.2 | jq -e ".geometry.background.color == \"0xff89b4fa\""' >/dev/null \
  || { echo "space.2 did not pick up custom mauve colour: $(scripts/ui bar --query space.2)"; exit 1; }
echo "ok spacesd uses custom palette"

# Rendered skhdrc picks up custom focus_pinned binding (alt - p -> space 1).
scripts/ui key alt+p
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 1' >/dev/null \
  || { echo "custom alt+p hotkey did not focus space 1"; exit 1; }
echo "ok custom hotkey alt+p -> space 1"

scripts/ui snap --bar user-config-bar
