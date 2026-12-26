#!/usr/bin/env bash
# Usage: okiro.sh OKIRO_BIN SUBTEXT, with the event in sketchybar's $SENDER.

OKIRO_BIN="$1"
SUBTEXT="$2"

okiro() { [[ -x "$OKIRO_BIN" ]] && "$OKIRO_BIN" "$1" 2>/dev/null; }

show_offline() { sketchybar --set okiro icon="󰒲" icon.color="$SUBTEXT" label="" label.drawing=off; }

case "$SENDER" in
  # A daemon that refuses the toggle still knows its state, so only an unreachable one looks offline.
  mouse.clicked) okiro --toggle || okiro --bar-sync || show_offline ;;
  forced | routine) okiro --bar-sync || show_offline ;;
esac
