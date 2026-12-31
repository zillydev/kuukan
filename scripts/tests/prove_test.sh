#!/usr/bin/env bash
# Offline tests for the lock and screenshots of scripts/prove and for scripts/ui snap, with a fake guest in a
# throwaway folder.
set -euo pipefail

ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd -P)"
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
lacks_process() { if kill -0 "$1" 2>/dev/null; then return 1; fi; }

STATE="$T/state"
SHOT="$STATE/shots/proof-demo.png"
PNG="$STATE/proofs/demo.png"
mkdir -p "$T/bin" "$STATE/share" "$STATE/shots" "$STATE/proofs"
printf '\x89PNG\r\n\x1a\nfresh' >"$T/fresh.png"
printf '\x89PNG\r\n\x1a\nstale' >"$T/stale.png"

# A checkout with the real locks, a VM that is up unless $STATE/vm-down exists, and a local shell as its guest,
# with the share mapped to a folder.
fake_checkout() {
  mkdir -p "$1/scripts/vm" "$1/scripts/proofs"
  cat >"$1/scripts/vm/lib.sh" <<EOF
source "$ROOT/scripts/vm/lib.sh"
ROOT="$1" STATE="$STATE" SHARE="$STATE/share"
vm_running() { [[ ! -e "$STATE/vm-down" ]]; }
guest_exec() { sed "s|/Volumes/My Shared Files/agent|\$SHARE|g" | PATH="$T/bin:\$PATH" bash 2>&1; }
EOF
}

## scripts/prove, with scripts/ui and scripts/agent-app.sh stubbed.
P="$T/prove"
fake_checkout "$P"
cp "$ROOT/scripts/prove" "$P/scripts/prove"
LOCK="$STATE/prove.lock"
# Every step of every run, in the order they happened: "RUN STEP".
STEPS="$T/steps"
cat >"$P/scripts/agent-app.sh" <<EOF
#!/bin/sh
held=unlocked; [ ! -d "$LOCK" ] || held=locked
case \$1 in
  start) echo "\${RUN:-} start \$held" >>"$STEPS"; rm -f "$STATE/vm-down" ;;
  stop) echo "\${RUN:-} stop \$held" >>"$STEPS"; touch "$STATE/vm-down" ;;
  sync) [ -z "\${SYNC_FAILS:-}" ] ;;
esac
EOF
cat >"$P/scripts/ui" <<EOF
#!/bin/sh
case \$1 in
  dialog) exit 1 ;;
  run) echo "\${RUN:-} reset" >>"$STEPS" ;;
  snap)
    echo "\${RUN:-} snap" >>"$STEPS"
    case \${SNAP:-ok} in
      ok) cp "$T/fresh.png" "$STATE/shots/\$2.png" ;;
      fails) echo "agent: snap broke" >&2; exit 1 ;;
      empty) : >"$STATE/shots/\$2.png" ;;
      nuls) head -c 4096 /dev/zero >"$STATE/shots/\$2.png" ;;
    esac
    echo "$STATE/shots/\$2.png" ;;
esac
EOF
# With HOLD, the proof says it is running and goes on until the test lets it end.
cat >"$P/scripts/proofs/demo.sh" <<EOF
if [[ -n "\${HOLD:-}" ]]; then
  echo "\$\$" >"$T/proof.tmp" && mv "$T/proof.tmp" "$T/proof.pid"
  until [[ -e "$T/go" ]]; do /bin/sleep 0.05; done
fi
exit "\${PROOF_RC:-0}"
EOF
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
check "a passing run releases the lock" gone "$LOCK"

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
check "failed proof: releases the lock" gone "$LOCK"

touch "$STATE/vm-down"
rm -f "$STEPS"
rc=0
out="$(RUN=w "$P/scripts/prove" --wait 08 demo 2>&1)" || rc=$?
check "--wait 08: read as decimal, and the run starts the VM under the lock" grep -qx 'w start locked' "$STEPS"
check "--wait 08: passes" test "$rc" = 0

## Overlapping scripts/prove runs in one checkout.
wait_for() { # file; gives up after 20 s so that a broken lock fails the test instead of hanging it
  local i
  for ((i = 0; i < 400; i++)); do
    [[ ! -e "$1" ]] || return 0
    sleep 0.05
  done
  return 1
}
hold_run() { # RUN; leaves it in the middle of its proof, with its pid in held
  rm -f "$T/go" "$T/proof.pid" "$STEPS"
  touch "$STATE/vm-down"
  RUN=$1 HOLD=1 "$P/scripts/prove" demo >"$T/$1.out" 2>&1 &
  held=$!
  wait_for "$T/proof.pid"
}
# The lock polls with sleep, so a run that calls it has found the lock taken.
mkdir "$T/waitbin"
printf '#!/bin/sh\ntouch "%s"\nexec /bin/sleep "$@"\n' "$T/waiting" >"$T/waitbin/sleep"
chmod +x "$T/waitbin/sleep"

check "overlap: the first run reaches its proof" hold_run a
for wait_args in "" "--wait 1"; do
  rc=0
  # shellcheck disable=SC2086
  out="$(RUN=late "$P/scripts/prove" $wait_args demo 2>&1)" || rc=$?
  check "overlap, ${wait_args:-no --wait}: the second run fails" test "$rc" = 1
  check "overlap, ${wait_args:-no --wait}: it names the lock and its holder" has "$LOCK \(held by $held scripts/prove"
done
check "overlap: the first run still holds the lock" grep -q "^$held " "$LOCK/holder"

RUN=b PATH="$T/waitbin:$PATH" "$P/scripts/prove" --wait 60 demo >"$T/b.out" 2>&1 &
second=$!
check "overlap, --wait 60: the second run waits" wait_for "$T/waiting"
touch "$T/go"
rc=0
wait "$held" || rc=$?
check "overlap: the first run passes" test "$rc" = 0
rc=0
wait "$second" || rc=$?
out="$(cat "$T/b.out")"
check "overlap: the second run passes after it" test "$rc" = 0
out="$(cat "$STEPS")"
check "overlap: no step of one run falls inside the other, and the VM stops under the lock" test "$out" = "a start locked
a reset
a snap
a stop locked
b start locked
b reset
b snap
b stop locked"
check "overlap: the lock is released at the end" gone "$LOCK"

check "signal: the run reaches its proof" hold_run c
kill -TERM "$held"
rc=0
wait "$held" || rc=$?
check "signal: exits 143" test "$rc" = 143
check "signal: the proof ends with its run" lacks_process "$(cat "$T/proof.pid")"
check "signal: the VM stops under the lock" grep -qx 'c stop locked' "$STEPS"
check "signal: the lock is released" gone "$LOCK"
touch "$T/go"
rm -f "$STATE/vm-down"

stale() { # holder pid; a lock taken at a time no process here started
  mkdir "$LOCK"
  echo "$1 scripts/prove" >"$LOCK/holder"
  echo "Thu Jan  1 00:00:00 2026" >"$LOCK/lstart"
}
true &
dead=$!
wait "$dead"
for pid in "$dead" "$$"; do
  what="a dead run"
  [[ "$pid" == "$dead" ]] || what="a pid that is another process now"
  stale "$pid"
  prove SNAP=ok
  check "stale lock of $what: reclaimed" test "$rc" = 0
  check "stale lock of $what: released afterwards" gone "$LOCK"
done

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
