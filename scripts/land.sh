#!/usr/bin/env bash
# Land <branch> on main as one squash commit, remove its worktree and branch, close its todos via ccm,
# and deploy main to the live desktop via scripts/live.sh (unless --no-deploy is passed). Run from the
# main checkout only after the user approves the merge.
# In a space (<space>/repos/<id> with worktrees under <space>/w/*/worktrees/*), `ccm repo land` squashes,
# pushes and cleans up. In a standalone checkout, squashes worktrees/<branch> locally without pushing.
set -euo pipefail

CCM="${CCM:-ccm}"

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
CCM_MSG=""
TODOS=()
NO_DEPLOY=""
append_msg() {
  if [[ -z "$CCM_MSG" ]]; then CCM_MSG="$1"; else CCM_MSG+=$'\n\n'"$1"; fi
}
while [[ $# -gt 0 ]]; do
  case "$1" in
    -m)
      [[ $# -ge 2 && -n "${2//[[:space:]]/}" ]] || usage
      MSG_ARGS+=(-m "$2")
      append_msg "$2"
      shift 2
      ;;
    -F)
      [[ $# -ge 2 && -f "$2" ]] || die "commit message file not found: ${2:-}"
      MSG_ARGS+=(-F "$2")
      file_msg="$(cat "$2")"
      [[ -n "${file_msg//[[:space:]]/}" ]] || usage
      append_msg "$file_msg"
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
      append_msg "$1"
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
SPACE=""
main_copy='^(.*)/repos/[0-9a-f]{8}-[0-9a-f]{4}-7[0-9a-f]{3}-[0-9a-f]{4}-[0-9a-f]{12}$'
if [[ "$TOP" =~ $main_copy && -d "${BASH_REMATCH[1]}/w" ]]; then SPACE="${BASH_REMATCH[1]}"; fi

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

# A landing origin accepted and ccm did not finish: its journal names the branch, and only ccm can check the rest.
PENDING=""
if [[ -n "$SPACE" ]]; then
  PENDING="$(grep -lF -e "\"branch\":\"$BRANCH\"" -e "\"branch\": \"$BRANCH\"" "$SPACE"/w/*.land.json 2>/dev/null | head -1 || true)"
fi
if [[ -n "$PENDING" ]]; then
  WORKSPACE="${PENDING%.land.json}"
  DIR="$(sed -n 's/.*"dir": *"\([^"]*\)".*/\1/p' "$PENDING" | head -1)"
elif [[ -n "$SPACE" ]]; then
  WT="$(git worktree list --porcelain | awk -v b="branch refs/heads/$BRANCH" '/^worktree /{p=substr($0,10)} $0==b{print p}')"
  [[ "$WT" == "$SPACE"/w/*/worktrees/* && -d "$WT" ]] || die "no workspace in $SPACE has $BRANCH open"
  AT="$WT"
  WORKSPACE="${WT%/worktrees/*}"
  DIR="$(basename "$WT")"
  git fetch -q origin main || die "could not fetch origin"
  git merge-base --is-ancestor refs/remotes/origin/main "refs/heads/$BRANCH" \
    || die "main has moved on origin since $BRANCH was rebased; rebase it on origin/main in its worktree, rerun make test, then land"
else
  WT="$TOP/worktrees/$BRANCH"
  AT="worktrees/$BRANCH"
fi

if [[ -z "$PENDING" ]]; then
  [[ -d "$WT" ]] || die "no worktree at $AT"
  WT="$(real "$WT")"
  [[ "$(git -C "$WT" rev-parse --show-toplevel 2>/dev/null || true)" == "$WT" ]] \
    || die "$AT is not a git worktree"
  [[ "$(real "$(git -C "$WT" rev-parse --path-format=absolute --git-common-dir)")" == "$GIT_COMMON" ]] \
    || die "$AT belongs to another repository"
  [[ "$(git -C "$WT" symbolic-ref --short -q HEAD || true)" == "$BRANCH" ]] \
    || die "$AT is not on branch $BRANCH"
  [[ -z "$(git -C "$WT" status --porcelain --untracked-files=all)" ]] \
    || die "$AT has uncommitted or untracked changes"
  [[ ! -e "$(git -C "$WT" rev-parse --path-format=absolute --git-dir)/locked" ]] \
    || die "$AT is locked; unlock it with 'git worktree unlock $AT' first"

  # Refuse to delete a worktree while its 4 GB agent VM is still running (would strand one of Apple's 2 VM slots).
  WT_ID="$(printf %s "$WT" | shasum | cut -c1-8)"
  WT_STATE="${LAND_VM_STATE_PREFIX:-/tmp/devkit-kuukan}$WT_ID"
  if [[ -f "$WT_STATE/app.pid" ]]; then
    vm_pid="$(cat "$WT_STATE/app.pid" 2>/dev/null || true)"
    vm_saved="$(cat "$WT_STATE/app.lstart" 2>/dev/null || true)"
    vm_now=""
    [[ -n "$vm_pid" ]] && vm_now="$(proc_lstart "$vm_pid")"
    if [[ -n "$vm_now" && ( -z "$vm_saved" || "$vm_now" == "$vm_saved" ) ]]; then
      die "agent VM wm-$WT_ID is still running for $AT (pid $vm_pid); stop it first: make -C $WT stop"
    fi
  fi

  [[ "$(git rev-list --count "main..refs/heads/$BRANCH")" -gt 0 ]] || die "$BRANCH has no commits that main lacks"
  git merge-base --is-ancestor main "refs/heads/$BRANCH" \
    || die "main has moved since $BRANCH was rebased; rebase it on main in its worktree, rerun make test, then land"
  [[ "$(git rev-parse "refs/heads/$BRANCH^{tree}")" != "$(git rev-parse 'main^{tree}')" ]] \
    || die "squashing $BRANCH into main changes nothing"
fi

if [[ -n "$SPACE" ]]; then
  (cd "$WORKSPACE" && "$CCM" repo land "$DIR" -m "$CCM_MSG") >/dev/null || {
    [[ ! -e "$WORKSPACE.land.json" ]] || die "origin accepted $BRANCH, but '$CCM repo land' did not finish (see above); fix that and run this again with the same arguments"
    die "'$CCM repo land $DIR' failed (see above); main is unchanged"
  }
  echo "landed $BRANCH on main and origin/main as $(git log -1 --format='%h %s')"
else
  main_before="$(git rev-parse HEAD)"
  git merge --squash -q "refs/heads/$BRANCH" >/dev/null || die "squash-merging $BRANCH failed; main is unchanged"
  if git diff --cached --quiet; then die "squashing $BRANCH into main changes nothing"; fi
  git commit -q "${MSG_ARGS[@]}" || die "the commit failed (see the hook output above); main is unchanged"
  landed=1
  echo "landed $BRANCH on main as $(git log -1 --format='%h %s')"

  git worktree remove "$WT" || die "committed, but could not remove $AT; remove it and delete $BRANCH by hand"
  d="$(dirname "$WT")"
  while [[ "$d" == "$TOP/worktrees/"* ]] && rmdir "$d" 2>/dev/null; do d="$(dirname "$d")"; done
  git worktree prune
  git branch -q -D "$BRANCH"
  echo "removed $AT and branch $BRANCH"
fi

for id in "${TODOS[@]+"${TODOS[@]}"}"; do
  "$CCM" todo "done" "$id" || warn "'$CCM todo done $id' failed; run it by hand"
done

echo
git worktree list
if [[ -z "$SPACE" ]]; then
  if git rev-parse -q --verify refs/remotes/origin/main >/dev/null; then
    echo "main is $(git rev-list --count refs/remotes/origin/main..main) commit(s) ahead of origin/main (not pushed)"
  else
    echo "no origin/main to compare main against (not pushed)"
  fi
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
