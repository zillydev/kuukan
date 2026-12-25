#!/usr/bin/env bash
# Prints config.default.json overlaid with ~/.config/kuukan/config.json (or KUUKAN_CONFIG), for the bar, yabai and skhd.
# Leaves out each value of another type than its default, as spacesd does; exits 1, with the defaults, for a file that is no JSON object.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
DEFAULT_CFG="$SCRIPT_DIR/../../config.default.json"
[[ -f "$DEFAULT_CFG" ]] || DEFAULT_CFG="$HOME/.config/kuukan/config.default.json"
USER_CFG="${KUUKAN_CONFIG:-$HOME/.config/kuukan/config.json}"

if [[ ! -f "$USER_CFG" ]]; then
  cat "$DEFAULT_CFG"
  exit
fi

if ! merged="$(jq -n --slurpfile d "$DEFAULT_CFG" --slurpfile u "$USER_CFG" '
  # null stands for the default, except that a null session_status_file turns the badges off.
  def unset($d): if type == "object" and ($d | type) == "object"
    then with_entries(select(.value != null or .key == "session_status_file") | .key as $k | .value |= unset($d[$k])) else . end;
  def unfit($d; $path):
    if . == null or $d == null then empty
    elif type != ($d | type) then $path
    elif type == "object" then keys[] as $k | .[$k] | unfit($d[$k]; $path + [$k])
    elif type == "array" then range(length) as $i | .[$i] | unfit($d[0]; $path + [$i])
    elif $path == ["bar", "height"] and (. <= 0 or . >= 500 or . != floor) then $path
    else empty end;
  if ($u | length) != 1 or ($u[0] | type) != "object" then error("not one JSON object") else . end
  | $d[0] as $d | $u[0] as $u | [$u | unfit($d; [])] as $bad
  | {config: ($d * ($u | delpaths($bad) | unset($d)) | .bar.height |= floor), bad: [$bad[] | map(tostring) | join(".")]}
')"; then
  echo "config: $USER_CFG is not a valid config, so its settings are not used; fix it and run make apply" >&2
  cat "$DEFAULT_CFG"
  exit 1
fi

jq -r --arg file "$USER_CFG" '.bad[] | "config: ignoring \(.) in \($file): not a value it can have"' <<<"$merged" >&2
jq .config <<<"$merged"
