# shellcheck shell=bash
# Sourced by scripts/agent-app.sh, scripts/ui and scripts/prove: where this checkout's agent VM lives
# and how to run a command in it.
ROOT="$(git -C "$(dirname "${BASH_SOURCE[0]}")" rev-parse --show-toplevel)"
# shellcheck disable=SC2034
MAIN="$(dirname "$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir)")"
ID="$(printf %s "$ROOT" | shasum | cut -c1-8)"
# Agent VM state lives under /tmp/devkit-kuukan<id>/ (app.pid, root, share/).
STATE="/tmp/devkit-kuukan$ID"
SHARE="$STATE/share"
# shellcheck disable=SC2034
VM="wm-$ID"
# shellcheck disable=SC2034
GOLDEN="${AGENT_GOLDEN:-wm-golden}"
# shellcheck disable=SC2034
VM_SLOT_LOCK="/tmp/devkit-kuukan-vm.lock"
# shellcheck disable=SC2034
VM_STATE_LOCK="$STATE/vm.lock"

die() { echo "agent: $*" >&2; exit 1; }
proc_lstart() { ps -o lstart= -p "$1" 2>/dev/null | sed 's/^ *//; s/ *$//'; }

# Atomic mkdir lock with PID+lstart stale reclaim so a crashed holder never wedges a VM slot.
vm_lock_acquire() {
  local lock=$1 timeout=${2:-60} label=${3:-vm}
  local end=$((SECONDS + timeout))
  mkdir -p "$(dirname "$lock")"
  while ! mkdir "$lock" 2>/dev/null; do
    local holder pid saved now
    holder="$(cat "$lock/holder" 2>/dev/null || true)"
    pid="${holder%% *}"
    saved="$(cat "$lock/lstart" 2>/dev/null || true)"
    now=""
    [[ -n "$pid" ]] && now="$(proc_lstart "$pid")"
    if [[ -n "$pid" && ( -z "$now" || ( -n "$saved" && "$now" != "$saved" ) ) ]]; then
      rm -rf "$lock"
      continue
    fi
    if ((SECONDS >= end)); then
      die "timed out waiting for lock $lock (held by ${holder:-unknown})"
    fi
    sleep 0.2
  done
  echo "$$ $label" >"$lock/holder"
  proc_lstart "$$" >"$lock/lstart"
}

vm_lock_release() {
  local lock=$1 holder
  holder="$(cat "$lock/holder" 2>/dev/null || true)"
  [[ "${holder%% *}" == "$$" ]] && rm -rf "$lock" || true
}

# The version of the golden image's provisioning this checkout would apply.
golden_stamp() { shasum "$ROOT/scripts/vm/provision-golden.sh" | cut -c1-12; }

# running_vms: one line per running tart VM, "NAME (checkout, idle Nm)" for an agent copy.
running_vms() {
  local name state
  tart list --format json | python3 -I -c 'import json, sys; [print(v["Name"]) for v in json.load(sys.stdin) if v["State"] == "running"]' |
    while read -r name; do
      state="/tmp/devkit-kuukan${name#wm-}"
      if [[ -f "$state/root" ]]; then
        echo "$name ($(cat "$state/root"), idle $((($(date +%s) - $(stat -f %m "$state/used" 2>/dev/null || date +%s)) / 60))m)"
      else
        echo "$name"
      fi
    done
}

vm_running() {
  [[ -f "$STATE/app.pid" ]] || return 1
  local pid saved now
  pid="$(cat "$STATE/app.pid" 2>/dev/null || true)"
  [[ -n "$pid" ]] || return 1
  now="$(proc_lstart "$pid")"
  [[ -n "$now" ]] || return 1
  saved="$(cat "$STATE/app.lstart" 2>/dev/null || true)"
  [[ -z "$saved" || "$now" == "$saved" ]]
}

# guest_exec TIMEOUT_S < script: runs the script in the guest as the logged-in user, prints its output,
# returns its exit code (124 on timeout).
guest_exec() {
  local timeout=${1:-60} id i rc=""
  id="c$(date +%s)$RANDOM"
  # Every command counts as use: a VM nobody drives for a while is stopped (agent-app.sh reap).
  : >"$STATE/used"
  { echo "#timeout $timeout"; cat; } >"$SHARE/q/$id.tmp" && mv "$SHARE/q/$id.tmp" "$SHARE/q/$id.sh"
  # The runner ends the job at the timeout; the margin lets its answer cross the share.
  for ((i = 0; i < (timeout + 5) * 5; i++)); do
    # The file can show up in the share empty or as NULs before the exit code in it does.
    [[ -s "$SHARE/out/$id.done" ]] && rc="$(tr -d '\0' <"$SHARE/out/$id.done")"
    [[ -n "$rc" ]] && break
    sleep 0.2
  done
  cat "$SHARE/out/$id.txt" 2>/dev/null
  if [[ -n "$rc" ]]; then
    rm -f "$SHARE/out/$id.txt" "$SHARE/out/$id.done"
    return "$rc"
  fi
  echo "agent: no reply from the guest within ${timeout}s" >&2
  return 124
}
