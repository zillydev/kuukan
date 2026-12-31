#!/usr/bin/env bash
# Bar audio_volume and appearance helpers, volume/status_detail/theme plugins, and sketchybarrc event wiring.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }
is() { if [[ "$2" == "$3" ]]; then ok "$1"; else fail "$1"; printf '  got:\n%s\n  want:\n%s\n' "$2" "$3"; fi; }
has() { if grep -q -- "$3" <<<"$2"; then ok "$1"; else fail "$1"; printf '  in:\n%s\n  want: %s\n' "$2" "$3"; fi; }
lacks() { if grep -q -- "$3" <<<"$2"; then fail "$1"; printf '  in:\n%s\n  forbid: %s\n' "$2" "$3"; else ok "$1"; fi; }

# Compiled helpers produce the expected output shapes.
av_out="$("$ROOT/sketchybar/plugins/audio_volume")"
av_line1="$(sed -n '1p' <<<"$av_out")"
if grep -qE '^[0-9]+ (true|false) (true|false)$' <<<"$av_line1"; then
  ok "audio_volume line 1 format ($av_line1)"
else
  fail "audio_volume line 1 format ($av_line1)"
fi

app_out="$("$ROOT/sketchybar/plugins/appearance")"
if [[ "$app_out" == "Dark" || "$app_out" == "Light" ]]; then
  ok "appearance output ($app_out)"
else
  fail "appearance output ($app_out)"
fi

# Stand-in environment for plugin scripts.
mkdir -p "$T/bin" "$T/plugins"
for c in sketchybar yabai sudo; do
  printf '#!/bin/sh\necho "$(basename "$0") $*" >>"$CALLS"\n' >"$T/bin/$c"
done
cat >"$T/bin/pmset" <<'SH'
#!/bin/sh
printf "Now drawing from 'AC Power'\n -InternalBattery-0 (id=1)\t82%%; charging; 0:45 remaining present: true\n"
SH
cp "$ROOT/sketchybar/plugins/volume.sh" "$ROOT/sketchybar/plugins/status_detail.sh" "$ROOT/sketchybar/plugins/theme.sh" "$T/plugins/"
cat >"$T/plugins/audio_volume" <<'SH'
#!/bin/sh
printf '%s\n%s\n' "${MOCK_AUDIO_STATE-50 false false}" "${MOCK_AUDIO_DEV-MacBook Pro Speakers}"
SH
cat >"$T/plugins/bt_battery" <<'SH'
#!/bin/sh
printf '%s\n' "${MOCK_BT_JSON:-[]}"
SH
cat >"$T/plugins/appearance" <<'SH'
#!/bin/sh
printf '%s\n' "${MOCK_APPEARANCE:-Dark}"
SH
chmod +x "$T/bin"/* "$T/plugins"/*
export CALLS="$T/calls" PATH="$T/bin:$PATH"

run_vol() {
  : >"$CALLS"
  MOCK_AUDIO_STATE="$1" NAME=volume sh "$T/plugins/volume.sh" "TestFont" "0xmut" "0xact"
  cat "$CALLS"
}

is "volume >50" "$(run_vol "75 false false")" "sketchybar --set volume icon=󰕾 icon.color=0xact icon.font=TestFont:Medium:20.0"
is "volume 1..50" "$(run_vol "25 false false")" "sketchybar --set volume icon=󰖀 icon.color=0xact icon.font=TestFont:Medium:20.0"
is "volume 0" "$(run_vol "0 false false")" "sketchybar --set volume icon=󰝟 icon.color=0xact icon.font=TestFont:Medium:20.0"
is "volume muted" "$(run_vol "60 true false")" "sketchybar --set volume icon=󰝟 icon.color=0xmut icon.font=TestFont:Medium:20.0"
is "volume bluetooth" "$(run_vol "60 false true")" "sketchybar --set volume icon=󰋋 icon.color=0xact icon.font=TestFont:Medium:17.0"
is "volume bluetooth muted" "$(run_vol "60 true true")" "sketchybar --set volume icon=󰝟 icon.color=0xmut icon.font=TestFont:Medium:17.0"

run_detail() {
  : >"$CALLS"
  MOCK_AUDIO_STATE="$1" MOCK_AUDIO_DEV="$2" MOCK_BT_JSON="$3" sh "$T/plugins/status_detail.sh"
  cat "$CALLS"
}

is "status_detail speakers" "$(run_detail "42 false false" "MacBook Pro Speakers" "[]")" \
  "sketchybar --set status.volume label=42% MacBook Pro Speakers --set status.battery label=82% Charging (0:45 remaining)"
is "status_detail muted with bt battery" "$(run_detail "42 true true" "WH-1000XM5" '[{"name":"WH-1000XM5","battery":90}]')" \
  "sketchybar --set status.volume label=Muted (WH-1000XM5) 󰁹90% --set status.battery label=82% Charging (0:45 remaining)"
is "status_detail no device" "$(run_detail "0 false false" "" "[]")" \
  "sketchybar --set status.volume label=0% --set status.battery label=82% Charging (0:45 remaining)"

run_theme() {
  : >"$CALLS"
  MOCK_APPEARANCE="$1" NAME=theme sh "$T/plugins/theme.sh" "" "0xdark" "0xlight"
  cat "$CALLS"
}

is "theme dark" "$(run_theme "Dark")" "sketchybar --set theme icon=󰖔 icon.color=0xdark"
is "theme light" "$(run_theme "Light")" "sketchybar --set theme icon=󰖙 icon.color=0xlight"

# sketchybarrc event wiring: no 5s bluetooth.status event, theme uses AppleInterfaceThemeChangedNotification.
: >"$CALLS"
printf '{}' >"$T/config.json"
: "$(KUUKAN_CONFIG="$T/config.json" SPACESD=/usr/bin/true bash "$ROOT/sketchybar/sketchybarrc" 9>&1 >/dev/null 2>"$T/err")"
rc_out="$(cat "$CALLS")"
lacks "sketchybarrc drops com.apple.bluetooth.status" "$rc_out" 'com\.apple\.bluetooth\.status'
lacks "sketchybarrc drops bluetooth_change subscription" "$rc_out" 'bluetooth_change'
has "volume subscribes to volume_change system_woke" "$rc_out" '--subscribe volume volume_change system_woke'
has "theme registers AppleInterfaceThemeChangedNotification" "$rc_out" '--add event theme_change AppleInterfaceThemeChangedNotification'
has "theme subscribes to theme_change system_woke" "$rc_out" '--subscribe theme mouse.clicked theme_change system_woke'
theme_line="$(grep -- '--add item theme q' <<<"$rc_out" || true)"
lacks "theme has no update_freq polling" "$theme_line" 'update_freq='

exit "$bad"
