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

BUNDLE_ID="dev.zilly.kuukan.spacelink"
plist_id="$(plutil -extract CFBundleIdentifier raw -o - "$app/Contents/Info.plist" 2>/dev/null || true)"
[[ "$plist_id" == "$BUNDLE_ID" ]] || { echo "spacelink: $app is not a $BUNDLE_ID bundle (got: ${plist_id:-missing})" >&2; exit 1; }

dest_dir="$(dirname "$DEST")"
mkdir -p "$dest_dir"
new="$dest_dir/.SpaceLink.app.installing.$$"
old="$dest_dir/.SpaceLink.app.replaced.$$"
trap 'rm -rf "$new"' EXIT
rm -rf "$new"
# The guest copies from a virtio-fs share, whose extended attributes do not copy.
ditto --noextattr --noqtn "$app" "$new"
codesign --verify --strict "$new" || { echo "spacelink: $app failed signature verification; rebuild with make build" >&2; exit 1; }
if [[ -e "$DEST" ]]; then
  # Block interrupts between moves so SpaceLink is never absent as the default browser.
  trap '' INT TERM
  mv "$DEST" "$old"
  if ! mv "$new" "$DEST"; then
    mv "$old" "$DEST"
    echo "spacelink: could not move new bundle into place; restored previous $DEST" >&2
    exit 1
  fi
  trap - INT TERM
  rm -rf "$old"
else
  mv "$new" "$DEST"
fi
"$LSREGISTER" -f "$DEST"
if [[ "$enabled" == true ]]; then
  echo "spacelink: installed $DEST; choose SpaceLink in System Settings > Desktop & Dock > Default web browser"
else
  echo "spacelink: updated $DEST; link_router.enabled is off, so it hands links straight to the browser"
fi
