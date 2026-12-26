#!/usr/bin/env bash
# Land worktrees/<branch> on main as one squash commit, remove the worktree and branch, close its todos,
# and deploy main to the live desktop via scripts/live.sh (unless --no-deploy is passed). Run from the
# main checkout only after the user approves the merge. Never pushes.
set -euo pipefail

PROJ="${PROJ:-proj}"

usage() {
  cat >&2 <<'EOF'
usage: scripts/land.sh <branch> (-m <msg> [-m <body...>] | -F <file> | "<msg>") [--todo <id> ...] [--no-deploy]
EOF
  exit 2
}
die() { printf 'land: %s\n' "$*" >&2; exit 1; }
warn() { printf 'land: warning: %s\n' "$*" >&2; }
real() { (cd "$1" && pwd -P); }
proc_lstart() { ps -o lstart= -p "$1" 2>/dev/null | sed 's/^ *//; s/ *$//'; }

[[ $# -ge 2 ]] || usage
BRANCH="$1"
shift
[[ -n "$BRANCH" && "$BRANCH" != -* ]] || usage

MSG_ARGS=()
TODOS=()
NO_DEPLOY=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    -m)
      [[ $# -ge 2 && -n "${2//[[:space:]]/}" ]] || usage
      MSG_ARGS+=(-m "$2")
      shift 2
      ;;
    -F)
      [[ $# -ge 2 && -f "$2" ]] || die "commit message file not found: ${2:-}"
      MSG_ARGS+=(-F "$2")
      shift 2
      ;;
    --todo)
      [[ $# -ge 2 && -n "$2" && "$2" != -* ]] || usage
      TODOS+=("$2")
      shift 2
      ;;
    --no-deploy)
      NO_DEPLOY=1
      shift
      ;;
    -*)
      usage
      ;;
    *)
      # Positional single message form, if no -m/-F has been given yet.
      [[ ${#MSG_ARGS[@]} -eq 0 && -n "${1//[[:space:]]/}" ]] || usage
      MSG_ARGS+=(-m "$1")
      shift
      ;;
  esac
done
[[ ${#MSG_ARGS[@]} -gt 0 ]] || usage
[[ "$BRANCH" != main ]] || die "refusing to land main onto itself"
git check-ref-format --branch "$BRANCH" >/dev/null 2>&1 || die "not a valid branch name: $BRANCH"

TOP="$(git rev-parse --show-toplevel 2>/dev/null)" || die "not inside a git repository"
TOP="$(real "$TOP")"
cd "$TOP"
GIT_DIR="$(real "$(git rev-parse --path-format=absolute --git-dir)")"
GIT_COMMON="$(real "$(git rev-parse --path-format=absolute --git-common-dir)")"
[[ "$GIT_DIR" == "$GIT_COMMON" ]] || die "run from the main checkout, not the linked worktree $TOP"

cur_branch="$(git symbolic-ref --short -q HEAD || true)"
if [[ "$cur_branch" != main ]]; then
  if [[ -z "$cur_branch" ]]; then
    die "the main checkout is detached (make try in progress?); return first with: make -C $TOP back"
  fi
  die "the main checkout is on '$cur_branch', not main"
fi

# Atomic lock shared with scripts/live.sh so landing and live deploys cannot race on main.
LOCK="$GIT_COMMON/land.lock"
if ! mkdir "$LOCK" 2>/dev/null; then
  holder="$(cat "$LOCK/holder" 2>/dev/null || true)"
  pid="${holder%% *}"
  saved="$(cat "$LOCK/lstart" 2>/dev/null || true)"
  now=""
  [[ -n "$pid" ]] && now="$(proc_lstart "$pid")"
  if [[ -n "$pid" && ( -z "$now" || ( -n "$saved" && "$now" != "$saved" ) ) ]]; then
    die "a dead process (${holder:-no holder}) left $LOCK; remove it if nothing runs, then retry"
  fi
  die "another land or live command holds main (${holder:-no holder yet}, $LOCK); retry once it finishes"
fi

main_before=""
landed=""
lock_held=1
release_lock() {
  if [[ -n "$lock_held" ]]; then
    rm -rf "$LOCK"
    lock_held=""
  fi
}
on_exit() {
  if [[ -n "$main_before" && -z "$landed" ]]; then
    git reset -q --hard "$main_before"
    rm -f "$GIT_DIR/SQUASH_MSG"
  fi
  release_lock
}
trap on_exit EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
echo "$$ land:$BRANCH" >"$LOCK/holder"
proc_lstart "$$" >"$LOCK/lstart"

[[ -z "$(git status --porcelain --untracked-files=all)" ]] || die "the main checkout has uncommitted or untracked changes"

WT="$TOP/worktrees/$BRANCH"
[[ -d "$WT" ]] || die "no worktree at worktrees/$BRANCH"
WT="$(real "$WT")"
[[ "$(git -C "$WT" rev-parse --show-toplevel 2>/dev/null || true)" == "$WT" ]] \
  || die "worktrees/$BRANCH is not a git worktree"
[[ "$(real "$(git -C "$WT" rev-parse --path-format=absolute --git-common-dir)")" == "$GIT_COMMON" ]] \
  || die "worktrees/$BRANCH belongs to another repository"
[[ "$(git -C "$WT" symbolic-ref --short -q HEAD || true)" == "$BRANCH" ]] \
  || die "worktrees/$BRANCH is not on branch $BRANCH"
[[ -z "$(git -C "$WT" status --porcelain --untracked-files=all)" ]] \
  || die "worktrees/$BRANCH has uncommitted or untracked changes"
[[ ! -e "$(git -C "$WT" rev-parse --path-format=absolute --git-dir)/locked" ]] \
  || die "worktrees/$BRANCH is locked; unlock it with 'git worktree unlock worktrees/$BRANCH' first"

# Refuse to delete a worktree while its 4 GB agent VM is still running (would strand one of Apple's 2 VM slots).
WT_ID="$(printf %s "$WT" | shasum | cut -c1-8)"
WT_STATE="${LAND_VM_STATE_PREFIX:-/tmp/devkit-kuukan}$WT_ID"
if [[ -f "$WT_STATE/app.pid" ]]; then
  vm_pid="$(cat "$WT_STATE/app.pid" 2>/dev/null || true)"
  vm_saved="$(cat "$WT_STATE/app.lstart" 2>/dev/null || true)"
  vm_now=""
  [[ -n "$vm_pid" ]] && vm_now="$(proc_lstart "$vm_pid")"
  if [[ -n "$vm_now" && ( -z "$vm_saved" || "$vm_now" == "$vm_saved" ) ]]; then
    die "agent VM wm-$WT_ID is still running for worktrees/$BRANCH (pid $vm_pid); stop it first: make -C $WT stop"
  fi
fi

[[ "$(git rev-list --count "main..refs/heads/$BRANCH")" -gt 0 ]] || die "$BRANCH has no commits that main lacks"
git merge-base --is-ancestor main "refs/heads/$BRANCH" \
  || die "main has moved since $BRANCH was rebased; rebase it on main in its worktree, rerun make test, then land"
[[ "$(git rev-parse "refs/heads/$BRANCH^{tree}")" != "$(git rev-parse 'main^{tree}')" ]] \
  || die "squashing $BRANCH into main changes nothing"

main_before="$(git rev-parse HEAD)"
git merge --squash -q "refs/heads/$BRANCH" >/dev/null || die "squash-merging $BRANCH failed; main is unchanged"
if git diff --cached --quiet; then die "squashing $BRANCH into main changes nothing"; fi
git commit -q "${MSG_ARGS[@]}" || die "the commit failed (see the hook output above); main is unchanged"
landed=1
echo "landed $BRANCH on main as $(git log -1 --format='%h %s')"

git worktree remove "$WT" || die "committed, but could not remove worktrees/$BRANCH; remove it and delete $BRANCH by hand"
d="$(dirname "$WT")"
while [[ "$d" == "$TOP/worktrees/"* ]] && rmdir "$d" 2>/dev/null; do d="$(dirname "$d")"; done
git worktree prune
git branch -q -D "$BRANCH"
echo "removed worktrees/$BRANCH and branch $BRANCH"

for id in "${TODOS[@]+"${TODOS[@]}"}"; do
  "$PROJ" todo "done" "$id" || warn "'$PROJ todo done $id' failed; run it by hand"
done

echo
git worktree list
if git rev-parse -q --verify refs/remotes/origin/main >/dev/null; then
  echo "main is $(git rev-list --count refs/remotes/origin/main..main) commit(s) ahead of origin/main (not pushed)"
else
  echo "no origin/main to compare main against (not pushed)"
fi

if [[ -x "$TOP/scripts/live.sh" ]]; then
  echo
  if [[ -n "$NO_DEPLOY" ]]; then
    echo "deploy deferred with --no-deploy; run: make -C $TOP deploy"
  else
    release_lock
    "$TOP/scripts/live.sh" deploy || die "landed $BRANCH on main, but deploy failed; fix that and run: make -C $TOP deploy"
  fi
fi
