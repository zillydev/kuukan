# spacesd runtime invariants

Operational invariants for `spacesd` (`spacesd/` C99 daemon, launchd agent `dev.zilly.spacesd`). Architecture and spec live in [docs/specs/2026-08-30-spacesd-design.md](specs/2026-08-30-spacesd-design.md).

## Event loop and wire protocols

- **SkyLight notifications require `RunApplicationEventLoop`:** bare `CFRunLoopRun` does not deliver CGS or `NSWorkspace` notifications.
- **Session status badges:** `spacesd` watches `claude-manager`'s `session-status.json` via `kqueue` (~34 ms badge latency) and paints `space.N` sketchybar items directly over sketchybar's CLI wire protocol (`src/bar.c`, ~29 ms focus → highlight). Before upgrading stock `sketchybar`, check `mach.c` diffs to verify the wire format matches `src/bar.c`.
- **State files:** space names are UUID-keyed in `~/.config/spacesd/names`; persisted mirror UUID pairs live in `~/.config/spacesd/mirrors`.
- **yabai SA socket coupling (`/tmp/yabai-sa_$USER.socket`):** `spacesd` sends raw SA opcodes directly to Dock.app (re-verify opcode enum values on any yabai upgrade):
  - `0x02` (`SA_OPCODE_SPACE_FOCUS`): pure display-content switch (`[int16 len][op][u64 sid]`) with no focus/cursor/animation.
  - `0x04` (space destroy): `struct.pack('<hBQ', 9, 0x04, sid)` with yabai's guards (`SLSSpaceGetType == 0`, not the display's last space) and verified-gone check; waits up to 2 s for the SA socket during yabai reloads.
  - `0x10` (`SLSOrderWindow`): Dock-side raise paired with `set_front` (SLPS) for `app` command (~450 ms condition-gated hold).
  - `0x13` (window to space): `struct.pack('<hBQI', 13, 0x13, sid, wid)` → `SLSMoveWindowsToManagedSpace`.

## Focus and Accessibility

- **Never Dock-switch an empty space:** `yabai -m space --focus` is only safe on a space that has windows. On an empty space, macOS focus restoration falls back to the MRU app anywhere and yanks that app's display to its space. `cmd_focus` Dock-switches the windowed half of a mirror pair (near display preferred) and raw-SA-switches the other.
- **Real app activation needs Accessibility (`ax=1`):** on macOS 27 (Tahoe), window-server calls (`set_front` / synthetic key events) raise a window without activating the app (grey traffic lights, no keyboard input until clicked). `sls_window_ax_focus` sets `AXFrontmost`, `AXMain`, and `AXRaise`.
- **Stable code-signing identity:** ad-hoc binaries lose their Accessibility grant on every rebuild. `spacesd` is signed with the self-signed keychain cert `spacesd-selfsign` (`make install` runs `spacesd/scripts/setup-codesign.sh` idempotently; grant binds to `identifier spacesd` + certificate leaf hash), and `DEPLOY=1` builds refuse to compile if the cert is missing from `login.keychain-db`. Moving the binary path or losing the grant sets `ax=0` in `spacesd -m status` and startup logs; `scripts/live.sh` checks `ax=1` after restarting `spacesd` and warns with `-m axprompt` and the macOS 27 pane (**Privacy & Security → Device Control and Data Access**). `app_claim` degrades to window-server ordering when `ax=0`, `sls_dock_badges` logs once and stops reading Dock badges until recovered, and `cmd_app` always runs `app_claim` without gating on the globally active space (so shortcuts work from D2).

## Display hotplug, mirrors, and yabai lag

- **yabai indices lag SkyLight after display changes:** `spacesd`'s mission-control order (`g_sp`) comes from SkyLight live, while yabai resolves `space N` / `window W --space N` through its own cached space list. In that window, index `N` can name a different space or fail with `"could not locate the space to act on!"`. `destroy_space()` and `move_window()` therefore use SA opcodes by `sid`/`wid` (never indices), and every remaining index-based yabai call is gated by `yabai_agrees(i)` (verifying `query --spaces --space N` matches `g_sp[i].uuid`, retrying 8×100 ms).
- **Drain mirrors before destroy:** `yabai space N --destroy` dumps any windows on that space onto space 1 (the pinned space). `mirror_disconnect` drains every window off each mirror onto its primary (re-resolving both by UUID) and destroys only once confirmed empty, otherwise defers (`log_layout("disc-before/after")`).
- **Display flap hardening:** plugging a cable and powering the monitor on causes macOS to re-enumerate (connect → remove → connect within ~10 s). `on_display_reconfig` uses a 1.5 s trailing sequence-gated debounce; `mirrors_persist` is skipped while `g_connecting` or `g_reconfig_pending`; `PULL` (`user_space_on_d2`) only pulls D2 spaces that are named or hold non-mirror windows; and the window snapshot restores windows to their mirrors on reconnect.
- **Orphan mirror sweep:** `sweep_orphan_mirrors()` (from `sync_now`/`full_resync`, gated on `!g_connecting && !g_reconfig_pending && d2 > d1generals`) destroys one empty, unpaired excess D2 space per pass. (`yabai -m space --create` always creates on D1, so testing a D2 orphan requires create then `space N --display 2`.)
- **Stray sketchybar items after replug:** sketchybar recomputes each space item's `associated_display` only in `bar_manager_handle_space_change`, which Dock-side SA switches can miss. `full_resync` sends `--trigger space_change` over the bar wire. Diagnose off-screen/misplaced items with `sketchybar --query space.N | jq .bounding_rects` (off-screen reports origin `-9999`).
- **Theater mode backdrop & bar routing:** `spacesd -m theater` (`shift+alt+f`) keys state by Space UUID (`g_theater`), places its borderless `#000000` non-activating `NSPanel` at `NSNormalWindowLevel - 1` (strictly below all layer-0 windows and SketchyBar, above wallpaper/desktop icons, single-Space pinned, absorbing clicks without activating), and `rebuild_windows()` skips `spacesd`'s own `pid` so backdrops never count as user windows (`win_on_sid`, destroy, or mirror drain). Bar visibility is recomputed on every space switch/repaint from `theater_bar_plan()` using `display=<csv>` for partial dual-display theater and `drawing=off` + `media.anchor updates=off` when all displays are in theater. Manual exit only; destroyed Spaces prune orphaned entries in `theater_sync_spaces()`.
- **Restarting after plist changes:** `launchctl kickstart -k gui/$UID/dev.zilly.spacesd` restarts the binary without re-reading plist arguments; plist edits require `bootout` + `bootstrap`.

## Diagnostics & upgrade checks

Verified baseline (2026-12): macOS 27.0 (Tahoe), stock Homebrew `yabai` + SA, stock `sketchybar`, stock `skhd`, Edge 158.

- **Daemon health & Accessibility (`ax=1`):** `~/.config/kuukan/spacesd/bin/spacesd -m status`
- **Daemon logs:** `tail -n 50 /tmp/spacesd.err.log`
- **Bar item placement / visibility:** `sketchybar --query space.2 | jq '{drawing: .geometry.drawing, rect: .bounding_rects}'`
- **SpaceLink routing trace:** `log show --last 2m --predicate 'subsystem == "dev.zilly.kuukan.spacelink"'`
- **Offline mirror & render verification:** `make -C spacesd test` runs both `bin/test` (parsers, model, config contract) and `bin/replay_test` (virtual-clock dual-display hotplug, flap debounce, yabai lag, disconnect retry, orphan sweep, and bar diff/recovery) under ASan + UBSan.
- **Before upgrading `yabai` or `sketchybar`:** diff upstream `yabai` `src/osax/common.h` / `src/osax/sa_loader.c` against `spacesd/src/yabai_ipc.c` opcodes (`0x02`, `0x04`, `0x10`, `0x13`), and diff `sketchybar` `src/misc/mach.c` + `src/sketchybar.c` against `spacesd/src/bar.c` and `spacesd/src/skylight.c`.
