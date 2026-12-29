#!/usr/bin/env sh

PLUGIN_DIR="$(dirname "$0")"
FONT="${1:-JetBrainsMono Nerd Font}"
MUTED_COLOR="${2:-0xfff38ba8}"
ACTIVE_COLOR="${3:-0xff89b4fa}"

read -r VOLUME MUTED BT_OUT <<EOF
$("$PLUGIN_DIR/audio_volume" 2>/dev/null | sed -n '1p')
EOF
VOLUME="${VOLUME:-0}"

if [ "$BT_OUT" = "true" ]; then
  ICON="󰋋"
  FONT_SIZE="17.0"
elif [ "$VOLUME" -gt 50 ]; then
  ICON="󰕾"
  FONT_SIZE="20.0"
elif [ "$VOLUME" -gt 0 ]; then
  ICON="󰖀"
  FONT_SIZE="20.0"
else
  ICON="󰝟"
  FONT_SIZE="20.0"
fi

if [ "$MUTED" = "true" ]; then
  sketchybar --set "$NAME" icon="󰝟" icon.color="$MUTED_COLOR" icon.font="$FONT:Medium:$FONT_SIZE"
else
  sketchybar --set "$NAME" icon="$ICON" icon.color="$ACTIVE_COLOR" icon.font="$FONT:Medium:$FONT_SIZE"
fi
