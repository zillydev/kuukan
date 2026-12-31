#!/usr/bin/env bash
# Every proof finds its own checkout from outside a git repository, and with CDPATH naming another one.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
T="$(cd "$T" && pwd -P)"
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }

# Checkouts whose scripts record where a proof called them and fail, so no proof reaches a VM.
for c in checkout decoy; do
  mkdir -p "$T/$c/scripts/proofs"
  cp "$ROOT"/scripts/proofs/*.sh "$T/$c/scripts/proofs/"
  printf '#!/bin/sh\npwd -P >>"%s/ran"\nexit 1\n' "$T" | tee "$T/$c/scripts/ui" >"$T/$c/scripts/agent-app.sh"
  chmod +x "$T/$c/scripts/ui" "$T/$c/scripts/agent-app.sh"
done
mkdir "$T/elsewhere"

# lands NAME DIR CDPATH SCRIPT: SCRIPT, run from DIR, calls the checkout's scripts and no others.
lands() {
  local out
  rm -f "$T/ran"
  out="$(cd "$2" && CDPATH="$3" OKIRO_BIN=/usr/bin/true bash "$4" 2>&1)" || true
  if [[ -f "$T/ran" && "$(sort -u "$T/ran")" == "$T/checkout" ]]; then ok "$1"; else fail "$1"$'\n'"$out"; fi
}
for p in "$T"/checkout/scripts/proofs/*.sh; do
  name="$(basename "$p" .sh)"
  lands "$name: outside a repository" "$T/elsewhere" "" "$p"
  lands "$name: CDPATH=." "$T/checkout" . "scripts/proofs/$name.sh"
  lands "$name: CDPATH names another checkout" "$T/checkout" "$T/decoy" "scripts/proofs/$name.sh"
done

exit $bad
