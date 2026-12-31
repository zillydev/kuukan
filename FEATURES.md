# kuukan — Features

A macOS desktop environment built around SketchyBar (Catppuccin Mocha), yabai, skhd, SpaceLink, and `spacesd`, a native C space-policy daemon, all driven from a single user config file.

> **Maintenance:** this is the index of what kuukan can do now. Add an entry on the feature branch, as the last step before merging a NEW capability, so it lands in the same commit as the feature. Only a substantive, user-facing capability gets one. Group entries under area headings. Each is `- **Name** — one or two lines on what it does for the user. Reach: how a user gets there. Proof: scripts/proofs/<name>.sh` (or `host-only (<reason>)`), ending with `→ <spec filename>` when it has a design spec in `docs/specs/`.

## Configuration

- **Single user config** — `~/.config/kuukan/config.json` (overlaid on `config.default.json`) configures pinned apps, hotkeys, bar widgets, todo markdown files, palette colours, window manager layout/rules, link routing, and optional session-status watching; `make apply` regenerates `skhdrc` and reloads every service. Reach: edit `~/.config/kuukan/config.json` and run `make apply`. Proof: scripts/proofs/user-config.sh

## Spaces

- **Space strip** — numbered space items on the left of the bar, labelled, badged and highlighted by spacesd; clicking one focuses that space. Reach: the bar's left side; click a space item. Proof: scripts/proofs/space-click.sh
- **Space hotkeys** — alt+1…0 focus spaces 2–11, shift+alt+N sends the focused window there, alt+g goes to the pinned space, shift+alt+h/l move a space, alt+n/r/w create, rename and destroy. Reach: the hotkeys. Proof: scripts/proofs/space-focus.sh, scripts/proofs/space-lifecycle.sh
- **Session badges** — space items distinguish `waiting` (yellow `󰀨`), `unread` (blue `󰚩`), `running` (green), and `background` (teal `󰒓`) sessions from `session_status_file` in that colour priority, matching the claude-manager app palette and stacking glyphs when a space has multiple active states. Reach: the space items; write a session status file. Proof: scripts/proofs/session-badges.sh → 2026-08-30-spacesd-design
- **Second-display mirroring** — with a second display connected, every general space gets a mirror on it and the two displays always show the same pair; focusing, sending, creating, moving and destroying act on the pair, a window sent to a smaller display is moved and shrunk to fit under its bar, and unplugging the display folds each mirror's windows back onto its space. Reach: connect a second display; the space hotkeys. Proof: scripts/proofs/second-display.sh, scripts/proofs/fullscreen-spaces.sh, scripts/proofs/unplug-keeps-windows.sh, `spacesd/tests/replay_test.c` (offline replay of flap and disconnect) → 2026-08-30-spacesd-design

## Apps

- **Pinned apps** — configurable app buttons on the bar with Dock unread badges (default: Slack, Discord, Beeper) and hotkeys bring the app forward on space 1. Reach: click an app item or press its hotkey. Proof: scripts/proofs/bar-items.sh, scripts/proofs/pinned-app.sh
- **Links on the active Space** — SpaceLink, chosen as the default web browser, opens each link in Edge (or another Chromium browser) on the Space you are on: a tab in that Space's window, or a new window when it has none, never switching Spaces. Reach: set `link_router.enabled` in `~/.config/kuukan/config.json`, run `make apply`, choose SpaceLink in System Settings → Desktop & Dock → Default web browser. Proof: scripts/proofs/link-router.sh → 2026-12-05-spacelink-design
- **Window layout and snapping** — configurable layout (default floating) with gaps and a bar-sized top inset, pinned apps on space 1, alt-drag to move or resize, and keys that place the focused window in its display's area under the bar: maximized, left half, right half, or centered at its own size; a window that cannot take the frame stays where it was. Reach: alt+f, alt+h, alt+l, alt+c (`hotkeys.maximize`, `snap_left`, `snap_right`, `center`), alt+drag. Proof: scripts/proofs/window-keys.sh, scripts/proofs/second-display.sh → 2026-08-30-spacesd-design
- **Native fullscreen toggle** — one key takes the focused window of any app into native macOS fullscreen and back, ending Theater mode first if the window is in it; a pinned window, or one without native fullscreen, stays as it is. Reach: fn+f (`hotkeys.fullscreen`). Proof: scripts/proofs/native-fullscreen.sh → 2026-08-30-spacesd-design
- **Auto-focus remaining window** — closing or minimizing the active app's last window on the current Space (while the app keeps running, e.g. with another window on another Space) focuses the topmost remaining visible window on that Space without switching Spaces. Reach: `cmd+w` or `cmd+m` on a multi-app Space. Proof: scripts/proofs/window-autofocus.sh, scripts/proofs/restore-minimized.sh
- **Theater mode** — per-Space, per-display toggle that maximizes and centers the focused window below SketchyBar over a solid-black click-absorbing backdrop behind all windows, hiding every bar widget except spaces, the bar pinned apps, and the clock until toggled off. Reach: shift+alt+f (`hotkeys.theater`). Proof: scripts/proofs/theater-mode.sh → 2026-12-13-theater-mode-design
- **Pin window on top** — toggles the focused window to float above normal windows with an accent border ring (`bar.colors.mauve`) and follow you across every Space (`sub-layer=above` + `sticky`), unpinning it onto whichever Space you are on when pressed again. Reach: shift+alt+p (`hotkeys.pin`). Proof: scripts/proofs/window-pin.sh

## Status

- **Clock and calendar** — date and time on the right; clicking shows the month's calendar. Reach: click the clock. Proof: scripts/proofs/bar-popups.sh
- **Battery and volume** — battery and volume icons with a detail popup: volume, output device, battery level and connected Bluetooth headphones' battery. Reach: click the battery or volume item. Proof: host-only (Bluetooth and battery hardware)
- **CPU and RAM** — stacked CPU and RAM percentages. Reach: the bar's right side. Proof: scripts/proofs/bar-items.sh
- **Todos** — configurable checklist widgets read Markdown files (e.g. Obsidian) and show Doing and To-do items in a popup. Reach: click a todo icon left of the notch. Proof: scripts/proofs/bar-popups.sh
- **Theme switcher** — toggles macOS light/dark appearance (through a configurable macOS Shortcut) and recolours the icon. Reach: click the theme item left of the notch. Proof: host-only (runs user's "Toggle Appearance" Shortcut)
- **Keep-awake** — one click starts or ends an `okiro` session that keeps the Mac awake; the icon-only button is the same size as the theme button, muted when idle and yellow when awake. Settings such as session length come from `~/.config/okiro/config.json`, applied on save. Reach: click the keep-awake icon left of the notch (needs the `okiro` daemon; `widgets.okiro` in the config). Proof: scripts/proofs/okiro.sh
- **Media** — now-playing popup right of the notch with cover, title, artist and back/play/next controls. Reach: click the media item. Proof: host-only (host `media-control` script and audio session)
- **Lock and wake** — the bar slides away on screen lock and animates back on unlock. Reach: lock and unlock macOS. Proof: host-only (screen lock/wake events)
