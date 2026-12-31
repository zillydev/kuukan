#!/usr/bin/env bash
# scripts/render-skhdrc.sh on throwaway configs: any hotkey can be turned off, and a failed render leaves skhdrc as it was.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }

render() { KUUKAN_CONFIG="$T/config.json" "$ROOT/scripts/render-skhdrc.sh" -o "$T/out/skhdrc"; }
only_skhdrc() { [[ "$(ls "$T/out")" == skhdrc ]]; }
mkdir "$T/out"

off=""
while IFS= read -r key; do
  jq -n --arg key "$key" '{hotkeys: {($key): ""}}' >"$T/config.json"
  echo OLD >"$T/out/skhdrc"
  render && [[ "$(head -1 "$T/out/skhdrc")" == '# Generated'* ]] && only_skhdrc || off+=" $key"
done < <(jq -r '.hotkeys | to_entries[] | select(.value | type == "string") | .key' "$ROOT/config.default.json")
if [[ -z "$off" ]]; then ok "each hotkey can be turned off"; else fail "turning these off breaks the render:$off"; fi

echo '{"hotkeys": {"restart_yabai": ""}}' >"$T/config.json"
render
if grep -q 'yabai --restart-service' "$T/out/skhdrc"; then fail "a hotkey turned off is not bound"; else ok "a hotkey turned off is not bound"; fi

bad_binds=""
while IFS='|' read -r key cmd; do
  jq -n --arg key "$key" '{hotkeys: {($key): "ctrl - 9"}}' >"$T/config.json"
  render && [[ "$(grep -c '^ctrl - 9 :' "$T/out/skhdrc")" == 1 ]] && grep -qE "^ctrl - 9 : .*spacesd -m $cmd\$" "$T/out/skhdrc" || bad_binds+=" $key"
done <<'BINDS'
maximize|maximize
snap_left|snap left
snap_right|snap right
center|center
fullscreen|fullscreen
theater|theater
pin|pin
move_space_left|move left
move_space_right|move right
destroy_space|destroy
BINDS
if [[ -z "$bad_binds" ]]; then ok "each hotkey runs its own command"; else fail "these hotkeys run something else:$bad_binds"; fi

echo '{"hotkeys": {"blacklist": 5, "theater": "alt - 9"}}' >"$T/config.json"
if render 2>"$T/err" && grep -q '^alt - 9 :' "$T/out/skhdrc" && grep -q 'ignoring hotkeys.blacklist in' "$T/err"; then
  ok "an unusable value is left out and named"
else
  fail "an unusable value is left out and named"
fi

echo '{"hotkeys": {"theater": "alt - 9",}}' >"$T/config.json"
echo OLD >"$T/out/skhdrc"
if render 2>/dev/null; then
  fail "a config it cannot render fails"
elif [[ "$(cat "$T/out/skhdrc")" == OLD ]] && only_skhdrc; then
  ok "a failed render leaves skhdrc alone and no temporary file"
else
  fail "a failed render leaves skhdrc alone and no temporary file"
fi

exit $bad
