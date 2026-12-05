# SpaceLink — open links on the active Space

Status: built; verified in the agent VM against Microsoft Edge 158 (`scripts/proofs/link-router.sh`); multi-display and the user's own Edge profile are checked on the user's Mac. Language: Swift. Code: `tools/spacelink/`.

## 1. Problem

Clicking a link on a Space with no browser window jumps to another Space that has one. `AppleSpacesSwitchOnActivate = false` does not help: LaunchServices hands the URL to Chromium (Edge), which puts the tab in its most recently active window and orders that window front, switching to its Space.

## 2. Goal

With `link_router.enabled` set and SpaceLink chosen as the default web browser, an `http`/`https` link (or an `.html`/`.xhtml` file):

- opens in a **new window on the active Space** when the browser has no window on screen there;
- opens as a **tab in the active Space's window** when it has one, also when a window on another Space was focused more recently;
- starts the browser on the active Space when it is not running;
- never switches Spaces.

SpaceLink holds no TCC grant and nothing stays resident: it quits 1.5 s after its last link.

Non-goals: per-URL rules or profile pickers (Finicky, Velja); non-Chromium browsers (Safari needs AppleScript and an Automation grant; Firefox is untested); setting the default browser itself (macOS asks the user to confirm).

## 3. Design

### App

`tools/spacelink/`: `Info.plist`, `Routing.swift` (the decisions, unit-tested by `test/main.swift` in `make test`) and `main.swift` (the app). `make build` produces `build/SpaceLink.noindex/SpaceLink.app`: bundle id `dev.zilly.kuukan.spacelink`, `LSUIElement`, ad-hoc signed, built for macOS 14 (a binary whose minimum is the build host's newer macOS is refused by an older one with `-10825`). The `.noindex` folder keeps Spotlight, and so LaunchServices, from registering a checkout's build next to the installed copy. The plist declares the `http`/`https` URL schemes and the `public.html`/`public.xhtml` document types (`LSHandlerRank = Alternate`); macOS lists an app under *Default web browser* only with both.

### Routing

LaunchServices starts SpaceLink and delivers `application(_:open:)`. On a background queue, for each batch of links:

1. Read `link_router` from `~/.config/kuukan/config.default.json` overlaid with `~/.config/kuukan/config.json`, per batch, so a config edit applies to the next link without a reinstall.
2. Find the browser (`browser_bundle_id`) and its running processes (`NSRunningApplication`).
3. When enabled and running, find the frontmost on-screen browser window: `CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements])` (front to back, no TCC needed) filtered to the browser's pids, layer 0, alpha > 0 and at least 350×250, which drops Chromium's small bubbles (a 320×152 one seen). Only windows on each display's active Space are on screen; minimized and hidden ones are not. Edge PWAs run under their own bundle ids and pids, so they never count.
4. Route:

| State | Route | How |
|---|---|---|
| `enabled` false | launch services | `NSWorkspace.open(urls, withApplicationAt: browser)`: what the browser itself would do, so turning SpaceLink off never breaks links |
| browser not running | launch services | the same; a cold start opens its first window on the active Space |
| running, no window on screen | new window | run `<browser>/Contents/MacOS/<executable> --new-window URLs` |
| running, a window on screen | tab | focus that window through yabai, then run `<executable> URLs` |

Running the browser's executable while it is running hands the arguments to the running browser over Chromium's singleton socket and exits; nothing goes through LaunchServices, which would activate the app and bring forward its most recent window on whatever Space. Only `http`, `https` and `file` URLs not starting with `-` become arguments, so a link never becomes a switch. A non-zero exit or a failure to run falls back to LaunchServices.

The tab route needs the yabai step because Chromium on macOS picks the window for a command-line URL by activation order alone, not by Space: with TextEdit focused over Space 2's Edge window and Space 3's Edge window focused last, the tab opens in Space 3's window and the desktop switches there. Focusing Space 2's window first makes it Chromium's most recent. SpaceLink sends `window --focus <CGWindowID>` over yabai's socket (`/tmp/yabai_$USER.socket`, the framing spacesd uses: Int32 length, NUL-terminated arguments, a closing NUL; a reply starting with BEL is a failure). yabai holds the Accessibility grant that takes; SpaceLink needs none. When yabai is unreachable or refuses, the link opens in a new window instead, which still stays on the Space.

Each route is logged: `log show --predicate 'subsystem == "dev.zilly.kuukan.spacelink"'`.

### Configuration

```json
"link_router": {
  "enabled": false,
  "browser_bundle_id": "com.microsoft.edgemac"
}
```

`browser_bundle_id` takes any Chromium browser (`com.google.Chrome`, `com.brave.Browser`). Links open in the browser's last-used profile.

A browser window visible on another display's active Space counts as on screen: a link clicked on display 1 while Edge shows on display 2 becomes a tab in display 2's window, with no Space switch. That matches kuukan's mirrored pairs, where both displays show one logical space.

### Install and lifecycle

`scripts/install-spacelink.sh APP` copies the app to `~/Applications/SpaceLink.app` (no `sudo`) and registers it with `lsregister -f`: when `link_router.enabled` is set, or to update a copy already there (a disabled SpaceLink passes links straight to the browser, so an existing default-browser choice keeps working). `make spacelink` builds and runs it; `make install` and `make apply` run `make spacelink`, and `scripts/live.sh` (`make try`/`back`/`deploy`) does when `tools/spacelink/` or the install script changed, so `make back` restores main's SpaceLink. The user then chooses SpaceLink once in *System Settings → Desktop & Dock → Default web browser*.

## 4. Verification

- `make test`: `build/spacelink-test` covers the config overlay, the route table, window selection (other apps, bubbles, layers, transparency, front-to-back order), the link filter and yabai's message framing; `scripts/live_test.sh` covers the `live.sh` step.
- `scripts/proofs/link-router.sh`, in the agent VM with a real Edge (copied from the host into `wm-golden`; `scripts/vm/guest-up.sh` sets its policies at each boot, since macOS clears managed preferences then): SpaceLink becomes the default browser (the handler entries the System Settings confirmation writes), links go through `open http://127.0.0.1:8765/…` (pages served in the guest, so titles are known and no internet is needed), and a yabai `space_changed` signal records any Space switch. Cases: cold start on Space 2 → Edge opens there; a second link → a tab in that window; Space 3 with no Edge window → a new window there; back on Space 2 with TextEdit focused over Edge and Space 3's Edge window focused last → the tab still opens in Space 2's window. Without the yabai focus step the last case fails on every run (the tab lands in Space 3's window and the desktop switches to Space 3).
- Spike measurements (macOS 27.0 VM, Edge 158, 50 ms Space polling): `open` latency 49–183 ms; a new window on the active Space also when `AppleSpacesSwitchOnActivate = true` and when Edge is hidden with Cmd+H.

Out of the VM's reach, checked on the user's Mac: two displays, the real Edge profile, and the System Settings default-browser picker itself.
