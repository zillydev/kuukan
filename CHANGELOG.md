# Changelog

What changed in each release, written for people using kuukan. Build-time and internal workflow detail is left out; the commit history has it.

> **Maintenance:** add entries under **Unreleased** on the feature branch, alongside the `FEATURES.md` update. At release time that heading becomes the version.

## Unreleased

### Added
- **Window snapping (`alt+h`, `alt+l`, `alt+c`):** snaps the focused window to the left or right half of the display's area under SketchyBar, or centers it at its current size (`hotkeys.snap_left`, `hotkeys.snap_right`, `hotkeys.center`). The keys apply system-wide, so apps do not receive them; set one to `""` to turn it off.
- **Native fullscreen (`fn+f`):** takes the focused window into native macOS fullscreen and back, also in apps such as Ghostty that do not have the shortcut (`hotkeys.fullscreen`). In Theater mode it ends that first; a pinned window has to be unpinned first. When it leaves, macOS puts the window where you last dragged it, not where a snapping key put it.
- **Pin window on top (`shift+alt+p`):** toggles the focused window to stay above normal windows with an accent border ring (`bar.colors.mauve`) and follow across all Spaces (`hotkeys.pin`); pressing it again unpins the window onto the Space you are currently viewing.
- **Keep-awake widget (`okiro`):** an icon left of the notch, between the todos and the theme toggle, keeps the Mac awake through the `okiro` daemon. Click it to start or end a session: a muted sleep icon means idle, a yellow coffee cup means the Mac is kept awake. `~/.config/okiro/config.json` sets how long a session lasts and whether the display may sleep. Set `widgets.okiro.bin` to the program's path, or `widgets.okiro.enabled` to `false` to remove it.
- **Auto-focus remaining window on close/minimize:** when the frontmost app closes or minimizes its last window on the active Space while staying open (such as with another window on a different Space), `spacesd` focuses the topmost remaining visible window on that Space without switching Spaces.
- **Theater mode (`shift+alt+f`):** per-Space, per-display toggle that maximizes and centers the focused window below SketchyBar (accounting for aspect-ratio-locked players like `mpv`) over a solid-black backdrop behind all windows, while hiding every bar widget except the space strip, pinned app icons, and date/time until manually toggled off.
- **Active-Space link routing (SpaceLink):** with `link_router.enabled` set in `config.json` and SpaceLink chosen as the default web browser, links open as a tab in that Space's Edge window (or a new Edge window when the Space has none) instead of switching Spaces.
- **Single user config:** `~/.config/kuukan/config.json` (overlaid on `config.default.json`) configures pinned apps, hotkeys, bar widgets, todo lists, colours, link routing, and window manager settings, applied with `make apply`.
- **Portable installation:** `make install` works from any clone path, creates the `spacesd-selfsign` signing certificate automatically, and renders `skhdrc` and the `spacesd` LaunchAgent plist without hardcoded paths.

### Changed
- **`alt+f` fills the whole area under the bar:** it maximizes the focused window in width as well as height.
- **Distinct session status indicators on spaces:** space items distinguish `waiting` (yellow `󰀨`), `unread` (blue `󰚩`), `running` (green), and `background` (teal `󰒓`) sessions from `session-status.json` in that colour priority, matching the `claude-manager` app palette and stacking glyphs when multiple states are active on one space.
- **Safer `spacesd` deploys & Accessibility diagnostics:** deploy builds refuse to fall back to ad-hoc signing when `spacesd-selfsign` is missing, `spacesd` logs its Accessibility status at startup and on Dock badge read failures, and restarts warn if Accessibility permission (`ax=0`) is missing.
- **Atomic SpaceLink updates:** installing or updating `~/Applications/SpaceLink.app` verifies the bundle signature and swaps it atomically with rollback on failure so the default browser is never left missing.

### Fixed
- **Bar items failing on an apostrophe in the config:** a todo file such as `~/Pat's Tasks/Todos.md`, and an app name, `okiro` path, theme shortcut, font or colour with an apostrophe or another shell character, reaches the bar's scripts exactly as written in `config.json`.
- **Long tasks running out of the todo popup:** the popup is wide enough for 45 characters, and a longer task, also one in Chinese, Japanese or Korean or with emoji, ends in `…` inside its right edge.
- **Slow space creation and closing (`alt+n`, `alt+w`):** `spacesd` polls for created and destroyed spaces at a 15 ms two-read settle interval without duplicate off-screen waits, redundant single-display mirror sweeps, or multi-step gone re-probes, keeping space creation and closing responsive on both single- and dual-display setups while preserving all transient-read safety guards.
- **Moving a space (`shift+alt+h`/`l`) crashing the Dock:** several moves in a row all work, and the space keeps its windows' focus.
- **Workspaces and mirrors removed by mistake, with two displays:** `spacesd` removes a space by itself only when it is empty, unnamed and on record as the mirror of a workspace that is gone, and one wrong answer from macOS no longer makes `alt+w`, `alt+r`, `alt+n`, `shift+alt+1`…`0`, a move or a display change act on another space. A space you have named stays, even when its saved name cannot be read.
- **Workspaces multiplying with each unplug and replug of the second display:** when `~/.config/spacesd/mirrors` cannot be read or saved, plugging the display in makes no mirrors and `alt+n` makes its workspace without one, and `spacesd` says why in its log, instead of leaving them behind as new workspaces at the next unplug. Once the file can be saved, plugging the display in again brings the mirrors back.
- **Windows pulled to another workspace when the second display changes:** unplugging or reconfiguring it leaves a window where you put it, or where another program moved it more than 5 seconds before, also right after a `shift+alt+1`…`0` or an `alt+w`, and a space of your own on the second display keeps its windows, also when you name a leftover mirror right after unplugging.
- **Windows left on space 1 after unplugging the second display:** they return to their own workspace also when macOS failed to list the windows just before or during the unplug.
- **Mirrors removed after a quick replug:** plugging the second display back in while `spacesd` is still cleaning up after the unplug keeps the mirrors it has not begun to remove.
- **A space renamed on a full disk:** the rename says it is not saved yet, and `spacesd` saves it once it can.
- **Focus given away while a window enters fullscreen:** `spacesd` no longer takes the window for a closed one and focuses another window on the space it came from.
- **Native fullscreen windows mixing up workspaces:** a fullscreen window's space shows `󰊓` on the bar and no longer renumbers the workspaces after it, and with two displays every workspace keeps its own mirror, so unplugging the display returns windows to the right workspace.
- **Space hotkeys past the last workspace, with two displays:** `alt+4` and `shift+alt+4` do nothing when there are three workspaces, instead of focusing workspace 1 or sending the window there.
- **Frozen bar and hotkeys when yabai stops answering:** `spacesd` gives up on an unanswered hotkey after 5 seconds, or 15 if yabai stops part way, and keeps the highlight and badges current, and SpaceLink opens the link in a new window instead of waiting.
- **Hotkeys pressed while yabai hangs all running afterwards:** a hotkey pressed while `spacesd` is stuck, or left waiting for more than a second, is dropped, so repeated `alt+w` presses during a hang no longer close more workspaces once it ends. Quick presses in a row still all work.
- **Windows too large for the display they are sent to:** sending a window to a smaller display (`shift+alt+1`…`0`, `shift+alt+g`), or closing a space (`alt+w`) whose windows are on the second display, moves it and shrinks only what does not fit, so its title bar stays below SketchyBar; a window that already fits keeps its size.
- **`alt+f` and Theater mode after sending a window to the other display:** both use the window's real position, so maximizing no longer throws it back to the display it came from.
- **`alt+f` on a window that cannot grow:** a window with a fixed or limited size, such as Calculator, stays where it was, and `spacesd -m maximize` answers with an error instead of "maximized".
- **Extra empty workspaces after a quick unplug:** unplugging the second display while its mirrors are still being created removes the ones made so far.
- **New space names that did not stick:** once 64 names are saved, a new one replaces the oldest name of a space that no longer exists.
- **Space names lost on a full disk:** `spacesd` replaces its saved space names and mirror pairs only after the new copy is completely written, and logs a save that fails.
- **Bar widgets still hidden after `spacesd` restarts in Theater mode:** `spacesd` shows the battery, volume, CPU, todo, theme and media widgets again when it starts.
- **`spacesd` CPU use growing while SketchyBar is stopped:** it tries to repaint the bar once a second, however long the bar is gone.
- **Changing `session_status_file`:** `make apply` moves session badges to the new file, or turns them off for `null`, without restarting `spacesd`.
- **Focus leaving an app that still has a window:** after you restore a minimized window, closing the app's other window keeps focus on the app.
- **Clearing a space's name:** `spacesd -m rename ""` removes the name of the current space.
- **Empty bar after a typo in `config.json`:** SketchyBar, yabai and `spacesd` use the default settings when `~/.config/kuukan/config.json` is not valid JSON, and `make apply` stops and says so. When only a value is unusable, such as text for the bar height, all of them leave out that value and `make apply` names it.
- **Pinned apps that open at login on another space:** yabai moves them to space 1 once it has read its config, and again whenever it restarts.
- **Theater mode on the first space macOS made:** `shift+alt+f` works there too, and its reply says when the window could not be resized.
- **Turning off the `restart_yabai` hotkey:** `make apply` renders the other hotkeys instead of stopping without a message.
- **`make install` without Homebrew's OpenSSL:** the `spacesd-selfsign` certificate can be made with the `openssl` macOS ships, and its unencrypted private key is deleted even when a step fails.
- **A deploy that leaves `spacesd` down:** `make try`, `make back` and `make deploy` fail, naming the log, when the restarted `spacesd` does not answer.
- **Running `make try`, `make back` or `make deploy` again after a failed step:** the second run applies everything the failed one left undone instead of reporting that nothing changes, also when it goes back to an older version.
- **Deploys that kept the old `spacesd`:** a change to its build settings rebuilds it, and a build whose signing fails is retried by the next run instead of counting as done.
- **Hotkey changes that never reached `skhd`:** `make apply`, `make try`, `make back` and `make deploy` stop before changing anything on the desktop, naming the fix, when `~/.config/skhd/skhdrc` does not link to the rendered `~/.config/kuukan/skhdrc`.
- **Stale Space session badges after atomic `session-status.json` updates:** `spacesd` keeps a permanent kqueue watch on the parent directory alongside the file watch, filters unrelated sibling files by `stat` signature, refreshes window membership when an unknown host window appears, and re-verifies the watcher on the 5 s sweep so rapid atomic renames can no longer strand badges on a stale state.
- **Dual-display space destroy (`alt+w`):** switches both displays off the closing pair before destroying the primary first and its mirror second, preventing failed destroys from desyncing displays or erasing surviving space names; `spacesd` also rejects stray CLI arguments and duplicate daemon launches over a live socket.
- **Pinned-app hotkey focus (`alt+d`, etc.):** brings a pinned app's window forward on space 1 even when macOS registers the app launch without a process id.
- **WindowServer Mach port leak from bar plugins:** volume and status popup scripts read CoreAudio directly through a compiled `audio_volume` helper instead of invoking `osascript`, the `volume` item drops the 5-second `com.apple.bluetooth.status` subscription, and the `theme` item reads `AppleInterfaceStyle` via `Foundation` on `AppleInterfaceThemeChangedNotification` instead of polling with an AppKit helper every 30 seconds.
