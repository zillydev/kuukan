#!/usr/bin/env bash
# SpaceLink, chosen as the default web browser, opens each link in Edge on the active Space: a cold start and a Space
# with no Edge window get a new window there, a Space with one gets a tab in it, also when another Space's Edge
# window was focused more recently. No link switches Spaces: a yabai space_changed signal records any switch.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."

# The user's two steps. System Settings asks to confirm a new default browser, which the VM cannot answer, so
# LaunchServices' handler list is written as that confirmation would write it.
scripts/ui run 'echo "{\"link_router\": {\"enabled\": true}}" >~/.config/kuukan/config.json'
scripts/agent-app.sh sync >/dev/null
scripts/ui run 'D=com.apple.LaunchServices/com.apple.launchservices.secure
for s in http https; do defaults write $D LSHandlers -array-add "{LSHandlerURLScheme=$s;LSHandlerRoleAll=dev.zilly.kuukan.spacelink;LSHandlerPreferredVersions={LSHandlerRoleAll=\"-\";};}"; done
for t in public.html public.xhtml; do defaults write $D LSHandlers -array-add "{LSHandlerContentType=$t;LSHandlerRoleAll=dev.zilly.kuukan.spacelink;LSHandlerPreferredVersions={LSHandlerRoleAll=\"-\";};}"; done
killall lsd
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f ~/Applications/SpaceLink.app'
scripts/ui until 'out="$(osascript -l JavaScript -e "ObjC.import(\"AppKit\"); \$.NSWorkspace.sharedWorkspace.URLForApplicationToOpenURL(\$.NSURL.URLWithString(\"https://example.com\")).path.js")"; grep -q /Applications/SpaceLink.app <<<"$out"' \
  || { echo "SpaceLink is not the default web browser"; exit 1; }

# Pages with known titles, over http and without the internet.
scripts/ui run 'mkdir -p /tmp/sl && for p in a b c d; do echo "<title>sl-$p</title>$p" >/tmp/sl/$p.html; done
nohup python3 -m http.server 8765 --bind 127.0.0.1 --directory /tmp/sl >/dev/null 2>&1 &'
trap 'scripts/ui run "pkill -f \"http.server 8765\"" >/dev/null || true' EXIT
scripts/ui until 'curl -fs http://127.0.0.1:8765/a.html >/dev/null' || { echo "the page server did not start"; exit 1; }
scripts/ui run 'yabai -m signal --add event=space_changed label=sl-trace action="echo \$YABAI_SPACE_INDEX >>/tmp/sl-trace"'

edges() { scripts/ui run "yabai -m query --windows --space $1 | jq '[.[] | select(.app == \"Microsoft Edge\")] | length'"; }
# link PAGE SPACE ROUTE: opens PAGE's link on SPACE and checks that SpaceLink chose ROUTE, that the page shows in
# a focused Edge window on SPACE, and that the Space never changed.
link() {
  local page=$1 space=$2 route=$3
  scripts/ui run "rm -f /tmp/sl-trace; open http://127.0.0.1:8765/$page.html"
  scripts/ui until --timeout 30 "yabai -m query --windows --window | jq -e '.app == \"Microsoft Edge\" and .space == $space and (.title | startswith(\"sl-$page\"))'" >/dev/null \
    || { echo "$page: no focused Edge window showing it on space $space: $(scripts/ui run 'yabai -m query --windows | jq -c ".[] | {app, space, title}"')"; exit 1; }
  # One `log show` can take over 5 s on a busy host.
  scripts/ui until --timeout 45 "last=\"\$(log show --last 1m --predicate 'subsystem == \"dev.zilly.kuukan.spacelink\"' | tail -1)\"; grep -q '\\] $route for 1 link' <<<\"\$last\"" \
    || { echo "$page: SpaceLink did not route it as $route: $(scripts/ui run "log show --last 1m --predicate 'subsystem == \"dev.zilly.kuukan.spacelink\"' | tail -3")"; exit 1; }
  scripts/ui run 'test ! -s /tmp/sl-trace' >/dev/null || { echo "$page: the Space changed: $(scripts/ui run 'tr "\n" " " </tmp/sl-trace')"; exit 1; }
}

scripts/ui key alt+1
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 2'
link a 2 "launch services"
echo "ok cold start -> Edge opens on space 2"

link b 2 tab
[[ "$(edges 2)" == 1 ]] || { echo "b: $(edges 2) Edge windows on space 2, not a tab in the one"; exit 1; }
echo "ok Edge on this Space -> a tab in its window"

# TextEdit over space 2's Edge window, so Edge's most recent window is the one about to open on space 3.
scripts/ui run 'open -a TextEdit'
scripts/ui until --timeout 20 'yabai -m query --windows --window | jq -e ".app == \"TextEdit\" and .space == 2"' >/dev/null
scripts/ui run 'yabai -m space --create'
scripts/ui key alt+2
scripts/ui until 'test "$(yabai -m query --spaces --space | jq .index)" = 3'
link c 3 "new window"
[[ "$(edges 3)" == 1 && "$(edges 2)" == 1 ]] || { echo "c: Edge windows: $(edges 2) on space 2, $(edges 3) on space 3"; exit 1; }
echo "ok no Edge on this Space -> a new window here"

scripts/ui key alt+1
scripts/ui until 'yabai -m query --windows --window | jq -e ".app == \"TextEdit\" and .space == 2"' >/dev/null
link d 2 tab
[[ "$(edges 2)" == 1 && "$(edges 3)" == 1 ]] || { echo "d: Edge windows: $(edges 2) on space 2, $(edges 3) on space 3"; exit 1; }
echo "ok space 3's Edge focused last -> the tab still opens in space 2's window"
