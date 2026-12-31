#!/usr/bin/env bash
# Moves the live desktop, which runs the main checkout, to a commit and applies what that changes.
# try/back are the user's to run; deploy applies main after a user-approved merge (user or agent).
set -euo pipefail

MAIN="${LIVE_MAIN:-$(dirname "$(git -C "$(dirname "${BASH_SOURCE[0]}")" rev-parse --path-format=absolute --git-common-dir)")}"
GIT_COMMON="$(git -C "$MAIN" rev-parse --path-format=absolute --git-common-dir)"
# The commits the desktop may run parts of, one per line: the last one fully applied, then any whose apply did not finish.
STAMP="$GIT_COMMON/live-commit"
LOCK="$GIT_COMMON/land.lock"
SERVICE="gui/$(id -u)/dev.zilly.spacesd"
AGENTS="${LIVE_AGENTS:-$HOME/Library/LaunchAgents}"
KUUKAN_CFG_DIR="${LIVE_CONFIG_DIR:-$HOME/.config/kuukan}"
CONFIG_PATHS='config\.default\.json$|spacesd/scripts/merged-config\.sh$'
SKHD_PATHS="^(skhd/|scripts/render-skhdrc\.sh$|$CONFIG_PATHS)"

usage() {
  cat >&2 <<'EOF'
live.sh try BRANCH   check BRANCH out in the main checkout (detached) and apply it
live.sh back         return the main checkout to main and apply that
live.sh deploy       apply the main checkout as it stands (after a merge)
Applying rebuilds a changed helper, rebuilds and reinstalls a changed SpaceLink, rebuilds and restarts a changed spacesd, restarts yabai for a changed
yabairc, and reloads skhd and the bar for their changed configs. LIVE_DRY=1 prints those steps and changes nothing, the checkout included.
EOF
  exit 1
}
die() { echo "live: $*" >&2; exit 1; }
record() {
  [[ -n "${LIVE_DRY:-}" ]] && return 0
  printf '%s\n' "$@" | awk '!seen[$0]++' >"$STAMP.new" && [[ -s "$STAMP.new" ]] && mv -f "$STAMP.new" "$STAMP" || die "cannot save $STAMP"
}
run() { if [[ -n "${LIVE_DRY:-}" ]]; then echo "would: $*"; else echo "+ $*"; "$@"; fi; }

proc_lstart() { ps -o lstart= -p "$1" 2>/dev/null | sed 's/^ *//; s/ *$//'; }

refuse_agent() {
  [[ -n "${LIVE_DRY:-}" || -n "${LIVE_ALLOW_AGENT:-}" ]] && return 0
  local v
  for v in CLAUDECODE CLAUDE_CODE_SESSION_ID CLAUDE_CODE_CHILD_SESSION ANTIGRAVITY_AGENT \
           ANTIGRAVITY_CONVERSATION_ID CODEX_SANDBOX CODEX_CI CODEX_THREAD_ID OPENCODE \
           CURSOR_AGENT T3CODE_THREAD_ID; do
    if [[ -n "${!v:-}" ]]; then
      echo "live: refusing to modify the live desktop from an agent shell ($v is set); use LIVE_DRY=1 to preview or give the user: make -C $MAIN $*" >&2
      exit 4
    fi
  done
}

acquire_lock() {
  [[ -n "${LIVE_DRY:-}" ]] && return 0
  if ! mkdir "$LOCK" 2>/dev/null; then
    local holder pid saved now
    holder="$(cat "$LOCK/holder" 2>/dev/null || true)"
    pid="${holder%% *}"
    saved="$(cat "$LOCK/lstart" 2>/dev/null || true)"
    now=""
    [[ -n "$pid" ]] && now="$(proc_lstart "$pid")"
    if [[ -n "$pid" && ( -z "$now" || ( -n "$saved" && "$now" != "$saved" ) ) ]]; then
      die "a dead process (${holder:-no holder}) left $LOCK; remove it if nothing is running, then retry"
    fi
    die "another land or live command holds $MAIN (${holder:-no holder yet}, $LOCK); retry once it finishes"
  fi
  trap 'rm -rf "$LOCK"' EXIT
  echo "$$ live:${1:-}" >"$LOCK/holder"
  proc_lstart "$$" >"$LOCK/lstart"
}

render_plist() {
  local commit=$1
  local src="$MAIN/spacesd/launchd/dev.zilly.spacesd.plist.in"
  local dst="$AGENTS/dev.zilly.spacesd.plist"
  if [[ -L "$dst" ]]; then
    echo "live: keeping externally managed plist symlink $dst -> $(readlink "$dst")"
    return 0
  fi
  if git -C "$MAIN" cat-file -e "$commit:spacesd/launchd/dev.zilly.spacesd.plist.in" 2>/dev/null; then
    if [[ -n "${LIVE_DRY:-}" ]]; then
      echo "would: render $src -> $dst"
    else
      echo "+ render $src -> $dst"
      mkdir -p "$AGENTS"
      sed "s|@SPACESD_BIN@|$MAIN/spacesd/bin/spacesd|g" "$src" >"$dst"
    fi
  else
    run cp "$MAIN/spacesd/launchd/dev.zilly.spacesd.plist" "$dst"
  fi
}

clean() {
  local dirty
  dirty="$(git -C "$MAIN" status --porcelain --untracked-files=no)"
  [[ -z "$dirty" ]] || die "$MAIN has uncommitted changes, so someone is working in the live checkout:"$'\n'"$dirty"
}

# applied: the recorded commits, or nothing when there is no record or git no longer has one of them.
applied() {
  local sha shas
  shas="$(cat "$STAMP" 2>/dev/null)" || return 0
  for sha in $shas; do git -C "$MAIN" cat-file -e "$sha^{commit}" 2>/dev/null || return 0; done
  echo "$shas"
}

# check_spacesd: fails when the restarted daemon never answers, and warns when it lacks Accessibility.
check_spacesd() {
  local bin="$MAIN/spacesd/bin/spacesd"
  [[ -x "$bin" ]] || return 0
  # launchd holds back a daemon that ran for less than ThrottleInterval (5 s), so a start can take that long.
  local st="" end=$((SECONDS + ${LIVE_STATUS_WAIT:-10}))
  until st="$("$bin" -m status 2>/dev/null)" && grep -qE '\bax=[01]\b' <<<"$st"; do
    if ((SECONDS >= end)); then
      echo "live: spacesd does not answer after its restart, so spaces have no highlight or hotkeys; its log is /tmp/spacesd.err.log" >&2
      return 1
    fi
    sleep 0.1
  done
  if grep -qE '\bax=0\b' <<<"$st"; then
    echo "live: WARNING: spacesd does not have Accessibility permission (ax=0); pinned-app badges and full app activation are degraded, and alt+f, alt+h, alt+l, alt+c, Theater mode and moves to a smaller display cannot place windows, and fn+f cannot toggle fullscreen." >&2
    echo "live: Run: $bin -m axprompt" >&2
    echo "live: Then enable spacesd in System Settings > Privacy & Security > Device Control and Data Access (Accessibility)." >&2
  fi
}

# changes OLD NEW: the files of NEW that differ from any commit in OLD; all of them for an empty OLD.
changes() {
  local sha
  if [[ -z "$1" ]]; then git -C "$MAIN" ls-tree -r --name-only "$2"; return; fi
  for sha in $1; do git -C "$MAIN" diff --name-only "$sha" "$2"; done
}

# check_link OLD NEW: runs before anything is applied, a dry run included, so a failure leaves nothing to undo.
check_link() {
  grep -qE "$SKHD_PATHS" <<<"$(changes "$1" "$2")" || return 0
  # A commit without the renderer has skhd read its own skhd/skhdrc.
  git -C "$MAIN" cat-file -e "$2:scripts/render-skhdrc.sh" 2>/dev/null || return 0
  "$(dirname "${BASH_SOURCE[0]}")/check-skhd-link.sh" "$KUUKAN_CFG_DIR/skhdrc" "$MAIN" || die "nothing was applied; fix the link and run this again"
}

# apply OLD NEW: brings the desktop from the commits in OLD to the checked-out NEW; an empty OLD applies everything.
# NEW joins the record before the first step and replaces it after the last, so a run that stops is redone or undone whole.
apply() {
  local old=$1 new=$2 changed did="" spacesd_restarted=""
  changed="$(changes "$old" "$new")"
  has() { grep -qE "$1" <<<"$changed"; }
  # The null commit, which git never has, keeps an unknown OLD unknown until everything is applied.
  # shellcheck disable=SC2086 # one argument per commit
  record ${old:-0000000000000000000000000000000000000000} "$new"

  if [[ -z "${LIVE_DRY:-}" ]]; then
    mkdir -p "$KUUKAN_CFG_DIR"
    ln -sfn "$MAIN/spacesd" "$KUUKAN_CFG_DIR/spacesd"
    [[ -f "$MAIN/config.default.json" ]] && ln -sfn "$MAIN/config.default.json" "$KUUKAN_CFG_DIR/config.default.json"
  fi

  if has '^sketchybar/plugins/[^/]+\.(swift|plist)$'; then
    run make -C "$MAIN" build || return 1
    if has '^sketchybar/plugins/bt_battery\.'; then echo "live: bt_battery was rebuilt; macOS may ask for its Bluetooth access again"; fi
    did=1
  fi
  if has '^(tools/spacelink/|scripts/install-spacelink\.sh$)'; then run make -C "$MAIN" spacelink || return 1; did=1; fi
  if has '^spacesd/(src/|vendor/|makefile$)'; then
    run make -C "$MAIN/spacesd" bin/spacesd DEPLOY=1 || return 1
  fi
  # kickstart does not re-read a plist, so a changed one is unloaded and loaded again.
  if has '^spacesd/launchd/'; then
    render_plist "$new" || return 1
    run launchctl bootout "$SERVICE" || true
    if [[ -z "${LIVE_DRY:-}" ]]; then
      local i=0
      while launchctl print "$SERVICE" >/dev/null 2>&1 && ((i < 30)); do
        sleep 0.1
        i=$((i + 1))
      done
    fi
    run launchctl bootstrap "${SERVICE%/*}" "$AGENTS/dev.zilly.spacesd.plist" || return 1
    spacesd_restarted=1
    did=1
  elif has '^spacesd/(src/|vendor/|makefile$)'; then
    run launchctl kickstart -k "$SERVICE" || return 1
    spacesd_restarted=1
    did=1
  fi
  if [[ -n "$spacesd_restarted" && -z "${LIVE_DRY:-}" ]]; then
    check_spacesd || return 1
  fi
  if has "^(yabai/yabairc$|$CONFIG_PATHS)"; then run yabai --restart-service || return 1; did=1; fi
  if has "^(sketchybar/|$CONFIG_PATHS)"; then run sketchybar --reload || return 1; did=1; fi
  # skhd watches ~/.config/skhd/skhdrc; regenerate if linked to kuukan's rendered skhdrc, then reload.
  if has "$SKHD_PATHS"; then
    if [[ -x "$MAIN/scripts/render-skhdrc.sh" && -f "$MAIN/config.default.json" ]]; then
      run "$MAIN/scripts/render-skhdrc.sh" -o "$KUUKAN_CFG_DIR/skhdrc" || return 1
    fi
    run skhd --reload || return 1
    did=1
  fi
  [[ -n "$did" ]] || echo "live: nothing on the desktop changes between ${old:0:7} and ${new:0:7}"
  record "$new"
}

# move TARGET [--detach]: checks TARGET out in the main checkout and applies the difference.
move() {
  local old new
  from="" # global, because the EXIT trap reads it after this function is gone
  clean
  if [[ -s "$STAMP" ]]; then old="$(applied)"; else old="$(git -C "$MAIN" rev-parse HEAD)"; fi
  new="$(git -C "$MAIN" rev-parse "$1^{commit}")"
  check_link "$old" "$new"
  from="$(git -C "$MAIN" symbolic-ref --short -q HEAD || git -C "$MAIN" rev-parse HEAD)"
  # The next run uses the checkout's live.sh, and another version may misread the record of an unfinished apply. So until
  # the apply is done, however this run ends, the checkout goes back to the version that wrote it.
  if [[ -z "${LIVE_DRY:-}" ]]; then
    git -C "$MAIN" diff --quiet HEAD "$new" -- scripts/live.sh \
      || trap 'git -C "$MAIN" checkout -q "$from" && echo "live: the checkout is back on $from" >&2; rm -rf "$LOCK"' EXIT
    git -C "$MAIN" checkout -q "$@"
  fi
  if ! apply "$old" "$new"; then
    die "applying $(git -C "$MAIN" describe --all --always "$new") failed; fix that and run this again, or return with: make -C $MAIN back"
  fi
  [[ -n "${LIVE_DRY:-}" ]] || trap 'rm -rf "$LOCK"' EXIT
}

case ${1:-} in
  try)
    [[ -n "${2:-}" ]] || die "usage: make -C $MAIN try BRANCH=<branch>"
    refuse_agent "try BRANCH=$2"
    sha="$(git -C "$MAIN" rev-parse -q --verify "$2^{commit}")" || die "no branch or commit $2"
    acquire_lock "try:$2"
    move "$sha" --detach
    [[ -n "${LIVE_DRY:-}" ]] || echo "live: the desktop is on $2 (${sha:0:7}). Return with: make -C $MAIN back"
    ;;
  back)
    refuse_agent back
    acquire_lock back
    move main
    [[ -n "${LIVE_DRY:-}" ]] || echo "live: the desktop is back on main"
    ;;
  deploy)
    acquire_lock deploy
    clean
    [[ "$(git -C "$MAIN" symbolic-ref --short -q HEAD || true)" == main ]] \
      || die "$MAIN is not on main (try in progress?); return with: make -C $MAIN back"
    old="$(applied)"
    new="$(git -C "$MAIN" rev-parse HEAD)"
    check_link "$old" "$new"
    apply "$old" "$new" || die "applying main failed; fix that and run it again"
    ;;
  *) usage ;;
esac
