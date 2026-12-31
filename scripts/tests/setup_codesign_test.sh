#!/usr/bin/env bash
# spacesd/scripts/setup-codesign.sh with a stand-in `security`, so no keychain is touched.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }

mkdir "$T/bin"
# Finds no certificate; an import keeps the bundle and records the folder it came from.
cat >"$T/bin/security" <<'EOF'
#!/bin/sh
[ "$1" = import ] || exit 1
cp "$2" "$OUT/c.p12"
dirname "$2" >"$OUT/tmpdir"
exit "${IMPORT_RC:-0}"
EOF
chmod +x "$T/bin/security"

setup() { OUT="$T" HOME="$T" PATH="$T/bin:$1:/usr/bin:/bin" sh "$ROOT/spacesd/scripts/setup-codesign.sh" >"$T/log" 2>&1; }
key_gone() { [[ -s "$T/tmpdir" && ! -e "$(cat "$T/tmpdir")" ]]; }

# The openssl macOS ships, then the one on PATH (Homebrew's, where it is installed).
for dir in /usr/bin "$(dirname "$(command -v openssl)")"; do
  rm -f "$T/c.p12" "$T/tmpdir"
  if setup "$dir" && [[ -s "$T/c.p12" ]] && key_gone; then ok "certificate made with $dir/openssl"; else fail "certificate made with $dir/openssl"$'\n'"$(cat "$T/log")"; fi
done

rm -f "$T/tmpdir"
if IMPORT_RC=1 setup /usr/bin; then fail "a failed import fails"; elif key_gone; then ok "a failed import removes the private key"; else fail "a failed import removes the private key"; fi

exit $bad
