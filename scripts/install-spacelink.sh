#!/usr/bin/env bash
# Copies SpaceLink.app (tools/spacelink) to ~/Applications and registers it with LaunchServices, so System Settings
# offers it as the default web browser. Installs when link_router.enabled is set and keeps an installed copy current
# either way: a disabled SpaceLink hands links straight to the browser, so a default-browser choice keeps working.
# Usage: install-spacelink.sh APP
set -euo pipefail
app=${1:?usage: install-spacelink.sh APP}
[[ -d "$app" ]] || { echo "spacelink: no app at $app (make build)" >&2; exit 1; }

SCRIPT_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
DEFAULT_CFG="$SCRIPT_DIR/../config.default.json"
[[ -f "$DEFAULT_CFG" ]] || DEFAULT_CFG="$HOME/.config/kuukan/config.default.json"
USER_CFG="${KUUKAN_CONFIG:-$HOME/.config/kuukan/config.json}"
DEST="${SPACELINK_DIR:-$HOME/Applications}/SpaceLink.app"
LSREGISTER=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister

if [[ -f "$USER_CFG" ]]; then
  enabled="$(jq -s '(.[0] * .[1]).link_router.enabled // false' "$DEFAULT_CFG" "$USER_CFG")"
else
  enabled="$(jq '.link_router.enabled // false' "$DEFAULT_CFG")"
fi
if [[ "$enabled" != true && ! -d "$DEST" ]]; then
  echo "spacelink: link_router.enabled is off; not installed"
  exit 0
fi

mkdir -p "$(dirname "$DEST")"
rm -rf "$DEST"
# The guest copies from a virtio-fs share, whose extended attributes do not copy.
ditto --noextattr --noqtn "$app" "$DEST"
"$LSREGISTER" -f "$DEST"
if [[ "$enabled" == true ]]; then
  echo "spacelink: installed $DEST; choose SpaceLink in System Settings > Desktop & Dock > Default web browser"
else
  echo "spacelink: updated $DEST; link_router.enabled is off, so it hands links straight to the browser"
fi
