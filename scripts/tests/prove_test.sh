#!/usr/bin/env bash
# Offline tests for the screenshots of scripts/prove and scripts/ui snap, with a fake guest in a throwaway folder.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd -P)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bad=0
ok() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; bad=1; }
check() { # name, then a command that must succeed
  local name=$1
  shift
  if "$@"; then ok "$name"; else fail "$name"$'\n'"${out:-}"; fi
}
has() { grep -qE -- "$1" <<<"$out"; }
lacks() { if has "$1"; then return 1; fi; }
gone() { [[ ! -e "$1" ]]; }

STATE="$T/state"
SHOT="$STATE/shots/proof-demo.png"
PNG="$STATE/proofs/demo.png"
mkdir -p "$T/bin" "$STATE/share" "$STATE/shots" "$STATE/proofs"
printf '\x89PNG\r\n\x1a\nfresh' >"$T/fresh.png"
printf '\x89PNG\r\n\x1a\nstale' >"$T/stale.png"

# A checkout whose VM is always up, and whose guest is a local shell with the share mapped to a folder.
fake_checkout() {
  mkdir -p "$1/scripts/vm" "$1/scripts/proofs"
  cat >"$1/scripts/vm/lib.sh" <<EOF
ROOT="$1" STATE="$STATE" SHARE="$STATE/share"
die() { echo "agent: \$*" >&2; exit 1; }
vm_running() { true; }
guest_exec() { sed "s|/Volumes/My Shared Files/agent|\$SHARE|g" | PATH="$T/bin:\$PATH" bash 2>&1; }
EOF
}

## scripts/prove, with scripts/ui and scripts/agent-app.sh stubbed.
P="$T/prove"
fake_checkout "$P"
cp "$ROOT/scripts/prove" "$P/scripts/prove"
cat >"$P/scripts/agent-app.sh" <<'EOF'
#!/bin/sh
[ "$1" != sync ] || [ -z "${SYNC_FAILS:-}" ]
EOF
cat >"$P/scripts/ui" <<EOF
#!/bin/sh
case \$1 in
  dialog) exit 1 ;;
  snap)
    case \${SNAP:-ok} in
      ok) cp "$T/fresh.png" "$STATE/shots/\$2.png" ;;
      fails) echo "agent: snap broke" >&2; exit 1 ;;
      empty) : >"$STATE/shots/\$2.png" ;;
      nuls) head -c 4096 /dev/zero >"$STATE/shots/\$2.png" ;;
    esac
    echo "$STATE/shots/\$2.png" ;;
esac
EOF
echo 'exit "${PROOF_RC:-0}"' >"$P/scripts/proofs/demo.sh"
chmod +x "$P/scripts/ui" "$P/scripts/agent-app.sh"

prove() { # VAR=value ...; leaves out, rc and an earlier run's PNGs for the run to deal with
  rm -f "$STATE"/proofs/* "$STATE"/shots/*
  cp "$T/stale.png" "$PNG"
  cp "$T/stale.png" "$SHOT"
  rc=0
  out="$(env "$@" "$P/scripts/prove" demo 2>&1)" || rc=$?
}

prove SNAP=ok
check "a fresh snap passes" has "^PASS  demo .*$PNG\$"
check "a fresh snap exits 0" test "$rc" = 0
check "a fresh snap replaces the earlier PNG" cmp -s "$T/fresh.png" "$PNG"

# "silent": ui claims success and prints a path it did not write.
for how in fails silent empty nuls; do
  prove SNAP=$how
  check "snap $how: FAIL, not PASS" has '^FAIL  demo .*no screenshot'
  check "snap $how: no PASS line" lacks '^PASS'
  check "snap $how: exits non-zero" test "$rc" != 0
  check "snap $how: the earlier PNG is gone" gone "$PNG"
  check "snap $how: offers no PNG as evidence" has '\(no snap, log: '
done
prove SNAP=fails
check "a failed snap's error is in the report" has 'agent: snap broke'

prove SYNC_FAILS=1
check "failed reset: FAIL without a PNG path" has '^FAIL  demo .*not reset.*\(no snap, log: '
check "failed reset: the earlier PNG is gone" gone "$PNG"

prove PROOF_RC=3
check "failed proof: names its snap" has '^FAIL  demo .*exit 3.*/demo-[0-9]+\.png, log: '
check "failed proof: that snap is this run's" cmp -s "$T/fresh.png" "$(sed -n 's/^FAIL.*(\(.*\.png\), log: .*/\1/p' <<<"$out")"

## scripts/ui snap, with screencapture stubbed.
U="$T/ui"
fake_checkout "$U"
cp "$ROOT/scripts/ui" "$U/scripts/ui"
cat >"$T/bin/screencapture" <<EOF
#!/bin/bash
echo x >>"$T/tries"
for f in "\$@"; do :; done
case \$CAPTURE in
  ok) ;;
  late) [ "\$(grep -c x "$T/tries")" -ge 3 ] || { echo "could not create image from display" >&2; exit 1; } ;;
  fails) echo "could not create image from display" >&2; exit 1 ;;
  lies) echo "cannot write file to intended destination" >&2; exit 0 ;;
esac
cp "$T/fresh.png" "\$f"
EOF
# The guest's cp, so a share that never delivers the content can be faked.
cat >"$T/bin/cp" <<'EOF'
#!/bin/bash
/bin/cp "$@" || exit
[ -z "${SHARE_NULS:-}" ] || [[ "$2" != */share/* ]] || head -c 13 /dev/zero >"$2"
EOF
chmod +x "$T/bin/screencapture" "$T/bin/cp"

snap() { # VAR=value ...
  rm -f "$T/tries"
  cp "$T/stale.png" "$SHOT"
  rc=0
  out="$(env SNAP_TIMEOUT_S=1 "$@" "$U/scripts/ui" snap proof-demo 2>&1)" || rc=$?
}

snap CAPTURE=ok
check "ui snap prints the PNG's path" test "$rc $out" = "0 $SHOT"
check "ui snap replaces the earlier PNG" cmp -s "$T/fresh.png" "$SHOT"
snap SNAP_TIMEOUT_S=10 CAPTURE=late
check "ui snap waits for a capture service that is restarting" test "$rc $out" = "0 $SHOT"
for how in fails lies; do
  snap CAPTURE=$how
  check "screencapture $how: ui snap fails" test "$rc" != 0
  check "screencapture $how: its message is shown" has 'could not create image|cannot write file'
  check "screencapture $how: the earlier PNG is gone" gone "$SHOT"
done
snap CAPTURE=ok SHARE_NULS=1
check "ui snap fails when the content never crosses the share" test "$rc" != 0
check "no NUL-filled PNG is left as the snap" gone "$SHOT"
check "ui snap leaves nothing in the share" test -z "$(ls -A "$STATE/share")"

[[ "$bad" == 0 ]] && echo "prove_test: ok"
exit "$bad"
