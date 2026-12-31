#!/usr/bin/env bash
# skhd only reads ~/.config/skhd/skhdrc, so a rendered skhdrc that path does not reach changes no hotkey.
# Usage: check-skhd-link.sh RENDERED_SKHDRC [CHECKOUT]   (CHECKOUT is the one to install from)
set -euo pipefail

rendered="${1:?usage: check-skhd-link.sh RENDERED_SKHDRC [CHECKOUT]}"
checkout="${2:-$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd -P)}"
dir="$HOME/.config/skhd"
loaded="$dir/skhdrc"
# The link is right even before the first render creates its target.
[[ "$loaded" -ef "$rendered" || "$(readlink "$loaded" || true)" == "$rendered" ]] && exit 0

# make install replaces nothing here except a ~/.config/skhd that links to its own skhd/.
in_way=""
if [[ -L "$dir" ]]; then
  [[ "$(readlink "$dir")" == "$checkout/skhd" ]] || in_way="$dir"
elif [[ -e "$loaded" || -L "$loaded" ]]; then
  in_way="$loaded"
fi
if [[ -e "$loaded" ]]; then found="resolves to $(readlink -f "$loaded")"; elif [[ -L "$loaded" ]]; then found="is a broken link"; else found="does not exist"; fi
echo "kuukan: skhd reads $loaded, which must link to $rendered but $found; to fix it, ${in_way:+move $in_way aside, then }run: make -C $checkout install" >&2
exit 1
