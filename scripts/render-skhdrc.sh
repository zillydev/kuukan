#!/usr/bin/env bash
# Generates an skhdrc from config.default.json overlaid with ~/.config/kuukan/config.json (or KUUKAN_CONFIG).
# Usage: render-skhdrc.sh [--default] [-o OUTFILE]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
DEFAULT_CFG="$SCRIPT_DIR/../config.default.json"
[[ -f "$DEFAULT_CFG" ]] || DEFAULT_CFG="$HOME/.config/kuukan/config.default.json"

use_default=""
out_file=""
while [[ $# -gt 0 ]]; do
  case $1 in
    --default) use_default=1; shift ;;
    -o) out_file="$2"; shift 2 ;;
    *) echo "usage: render-skhdrc.sh [--default] [-o OUTFILE]" >&2; exit 1 ;;
  esac
done

if [[ -n "$use_default" ]]; then
  CFG="$(cat "$DEFAULT_CFG")"
else
  MERGED_CFG="$SCRIPT_DIR/../spacesd/scripts/merged-config.sh"
  [[ -x "$MERGED_CFG" ]] || MERGED_CFG="$HOME/.config/kuukan/spacesd/scripts/merged-config.sh"
  CFG="$("$MERGED_CFG")"
fi

# shellcheck disable=SC2088 # emitted literally into skhdrc for skhd to expand at runtime
SPACESD='~/.config/kuukan/spacesd/bin/spacesd'
# shellcheck disable=SC2088
PROMPTS='~/.config/kuukan/spacesd/scripts'

render() {
  printf '# Generated from kuukan config — edit ~/.config/kuukan/config.json and run `make apply`.\n\n'

  local bl
  bl="$(jq -r '.hotkeys.blacklist // [] | .[] | "    \"" + . + "\""' <<<"$CFG")"
  if [[ -n "$bl" ]]; then
    printf '.blacklist [\n%s\n]\n\n' "$bl"
  fi

  local focus_pinned send_pinned focus_mod send_mod maximize snap_left snap_right center fullscreen theater pin move_left move_right create_sp rename_sp destroy_sp restart_yabai
  {
    IFS= read -r focus_pinned
    IFS= read -r send_pinned
    IFS= read -r focus_mod
    IFS= read -r send_mod
    IFS= read -r maximize
    IFS= read -r snap_left
    IFS= read -r snap_right
    IFS= read -r center
    IFS= read -r fullscreen
    IFS= read -r theater
    IFS= read -r pin
    IFS= read -r move_left
    IFS= read -r move_right
    IFS= read -r create_sp
    IFS= read -r rename_sp
    IFS= read -r destroy_sp
    IFS= read -r restart_yabai
  } < <(jq -r '
    .hotkeys | (
      (.focus_pinned // ""),
      (.send_pinned // ""),
      (.focus_space_mod // ""),
      (.send_space_mod // ""),
      (.maximize // ""),
      (.snap_left // ""),
      (.snap_right // ""),
      (.center // ""),
      (.fullscreen // ""),
      (.theater // ""),
      (.pin // ""),
      (.move_space_left // ""),
      (.move_space_right // ""),
      (.create_space // ""),
      (.rename_space // ""),
      (.destroy_space // ""),
      (.restart_yabai // "")
    )
  ' <<<"$CFG")

  printf '# ===== Pinned space & apps =====\n'
  [[ -n "$focus_pinned" ]] && printf '%s : yabai -m space --focus 1\n' "$focus_pinned"
  local hk app
  while IFS=$'\t' read -r hk app; do
    [[ -n "$hk" && -n "$app" ]] && printf '%s : %s -m app "%s"\n' "$hk" "$SPACESD" "$app"
  done < <(jq -r '.pinned_apps // [] | .[] | select((.hotkey // "") != "" and (.app // "") != "") | [.hotkey, .app] | @tsv' <<<"$CFG")
  printf '\n'

  if [[ -n "$focus_mod" ]]; then
    printf '# ===== Focus spaces (syncs mirror on secondary display) =====\n'
    local i key
    for i in 1 2 3 4 5 6 7 8 9 10; do
      key=$((i % 10))
      printf '%s - %d : %s -m focus w%d\n' "$focus_mod" "$key" "$SPACESD" "$i"
    done
    printf '\n'
  fi

  if [[ -n "$send_mod" ]]; then
    printf '# ===== Move window to space (toggle: primary -> mirror) =====\n'
    local i key
    for i in 1 2 3 4 5 6 7 8 9 10; do
      key=$((i % 10))
      printf '%s - %d : %s -m send w%d\n' "$send_mod" "$key" "$SPACESD" "$i"
    done
    printf '\n'
  fi

  printf '# ===== Windows & spaces =====\n'
  [[ -n "$maximize" ]] && printf '%s : %s -m maximize\n' "$maximize" "$SPACESD"
  [[ -n "$snap_left" ]] && printf '%s : %s -m snap left\n' "$snap_left" "$SPACESD"
  [[ -n "$snap_right" ]] && printf '%s : %s -m snap right\n' "$snap_right" "$SPACESD"
  [[ -n "$center" ]] && printf '%s : %s -m center\n' "$center" "$SPACESD"
  [[ -n "$fullscreen" ]] && printf '%s : %s -m fullscreen\n' "$fullscreen" "$SPACESD"
  [[ -n "$theater" ]] && printf '%s : %s -m theater\n' "$theater" "$SPACESD"
  [[ -n "$pin" ]] && printf '%s : %s -m pin\n' "$pin" "$SPACESD"
  [[ -n "$send_pinned" ]] && printf '%s : %s -m send 1 || [ $? -eq 75 ] || %s -m focus 1\n' "$send_pinned" "$SPACESD" "$SPACESD"
  [[ -n "$move_left" ]] && printf '%s : %s -m move left\n' "$move_left" "$SPACESD"
  [[ -n "$move_right" ]] && printf '%s : %s -m move right\n' "$move_right" "$SPACESD"
  [[ -n "$create_sp" ]] && printf '%s : %s/create_prompt.sh\n' "$create_sp" "$PROMPTS"
  [[ -n "$rename_sp" ]] && printf '%s : %s/rename_prompt.sh\n' "$rename_sp" "$PROMPTS"
  [[ -n "$destroy_sp" ]] && printf '%s : %s -m destroy\n' "$destroy_sp" "$SPACESD"
  [[ -n "$restart_yabai" ]] && printf '%s : yabai --restart-service\n' "$restart_yabai"
  # Under set -e the false test of an emptied last hotkey would end the script here.
  return 0
}

if [[ -n "$out_file" ]]; then
  mkdir -p "$(dirname "$out_file")"
  tmp="${out_file}.tmp.$$"
  trap 'rm -f "$tmp"' EXIT
  render >"$tmp"
  mv -f "$tmp" "$out_file"
else
  render
fi
