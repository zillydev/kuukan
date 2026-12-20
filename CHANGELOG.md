# Changelog

What changed in each release, written for people using kuukan. Build-time and internal workflow detail is left out; the commit history has it.

> **Maintenance:** add entries under **Unreleased** on the feature branch, alongside the `FEATURES.md` update. At release time that heading becomes the version.

## Unreleased

### Added
- **Auto-focus remaining window on close/minimize:** when the frontmost app closes or minimizes its last window on the active Space while staying open (such as with another window on a different Space), `spacesd` focuses the topmost remaining visible window on that Space without switching Spaces.
- **Theater mode (`shift+alt+f`):** per-Space, per-display toggle that maximizes and centers the focused window below SketchyBar (accounting for aspect-ratio-locked players like `mpv`) over a solid-black backdrop behind all windows, while hiding every bar widget except the space strip, pinned app icons, and date/time until manually toggled off.
- **Active-Space link routing (SpaceLink):** with `link_router.enabled` set in `config.json` and SpaceLink chosen as the default web browser, links open as a tab in that Space's Edge window (or a new Edge window when the Space has none) instead of switching Spaces.
- **Single user config:** `~/.config/kuukan/config.json` (overlaid on `config.default.json`) configures pinned apps, hotkeys, bar widgets, todo lists, colours, link routing, and window manager settings, applied with `make apply`.
- **Portable installation:** `make install` works from any clone path, creates the `spacesd-selfsign` signing certificate automatically, and renders `skhdrc` and the `spacesd` LaunchAgent plist without hardcoded paths.

### Changed
- **Distinct session status indicators on spaces:** space items now distinguish `waiting` (yellow `󰀨`), `unread` (blue `󰚩`), `running` (green, plus `󰑐` when paired with waiting/unread), and `background` (teal `󰒓`) sessions from `session-status.json`, matching the `claude-manager` app palette and stacking glyphs when multiple states are active on one space.
- **Safer `spacesd` deploys & Accessibility diagnostics:** deploy builds refuse to fall back to ad-hoc signing when `spacesd-selfsign` is missing, `spacesd` logs its Accessibility status at startup and on Dock badge read failures, and restarts warn if Accessibility permission (`ax=0`) is missing.
- **Atomic SpaceLink updates:** installing or updating `~/Applications/SpaceLink.app` verifies the bundle signature and swaps it atomically with rollback on failure so the default browser is never left missing.

### Fixed
- **Stale Space session badges after atomic `session-status.json` updates:** `spacesd` keeps a permanent kqueue watch on the parent directory alongside the file watch, filters unrelated sibling files by `stat` signature, refreshes window membership when an unknown host window appears, and re-verifies the watcher on the 5 s sweep so rapid atomic renames can no longer strand badges on a stale state.
- **Dual-display space destroy (`alt+w`):** switches both displays off the closing pair before destroying the primary first and its mirror second, preventing failed destroys from desyncing displays or erasing surviving space names; `spacesd` also rejects stray CLI arguments and duplicate daemon launches over a live socket.
- **Pinned-app hotkey focus (`alt+d`, etc.):** brings a pinned app's window forward on space 1 even when macOS registers the app launch without a process id.
