# Theater mode — per-Space maximized window over a black backdrop

Status: built; verified in the agent VM (`scripts/proofs/theater-mode.sh`) and offline replay tests (`spacesd/tests/replay_test.c`). Language: C99 + Objective-C (`spacesd/`).

## 1. Problem

Native macOS fullscreen hides SketchyBar, which hides space strips and agent session badges while watching video in `mpv`. Plain window maximization (`alt+f`) leaves SketchyBar visible, but the wallpaper shows behind the transparent bar and in any letterbox/pillarbox margins around an aspect-ratio-clamped player window.

## 2. Goal

Pressing `shift+alt+f` (`hotkeys.theater`) toggles **Theater mode** for the active Space on its display:

- **Window maximize and center:** if a window on the active Space is focused, save its frame, resize it to fit the usable area below SketchyBar (`display.w × (display.h - bar.height)`), re-read its actual frame after aspect-ratio clamping (`mpv`), and center it in that usable rect. On toggle-off, restore the saved frame if that window is still on the Space.
- **Per-Space solid-black backdrop:** cover the full display (`y = 0` to bottom, including behind transparent SketchyBar) with a borderless, opaque `#000000`, non-activating `NSPanel` pinned to that single Space, ordered below all normal windows and above wallpaper/desktop icons, silently absorbing mouse clicks so clicking black margins never defocuses `mpv`.
- **Per-display minimal SketchyBar:** on any display currently showing a Theater Space, keep only the space strip (`space.2`…`space.22`), the configured bar pinned-app icons (`apps_bracket`, `app.*`, `spacer.2`), and the clock (`clock`). Hide battery/volume (`status_bracket`), CPU/RAM (`cpu_bracket`), theme (`theme_bracket`), keep-awake (`okiro_bracket`), todos (`todo_bracket`, configured `todo.*`), and media (`media.spacer`, `media.anchor`), closing any open popups on hidden items.
- **Manual exit:** theater mode stays active on that Space across window closes, opens, and Space switches until toggled off with `shift+alt+f` (or until its window goes fullscreen with `fn+f`, or the Space itself is destroyed). Switching to another Space via `alt+N` immediately restores the full bar; switching back returns to the minimal bar and black backdrop.

Non-goals: mutating macOS desktop wallpaper preferences, auto-exiting on window close or focus loss, persisting theater mode across `spacesd` restarts, hiding `mpv`'s own window chrome.

## 3. State machine & invariants

State is keyed by Space UUID inside `spacesd` (`struct theater_entry` in `model.h`): `{ uuid, display, wid, has_saved_frame, was_tiled, saved_frame, panel }`. Because each Space lives on one display, keying by Space UUID enforces per-Space and per-display isolation automatically.

```mermaid
stateDiagram-v2
    [*] --> Normal
    Normal --> Theater : spacesd -m theater (save frame, resize+center, create backdrop, render bar)
    Theater --> Normal : spacesd -m theater (restore frame if wid on space, destroy backdrop, render bar)
    Theater --> Theater : space switch / wake / repaint / display resize (keep entry, re-apply bar visibility & backdrop bounds)
    Theater --> Normal : spacesd -m fullscreen on its window (as toggling off, then native fullscreen)
    Theater --> Normal : space destroyed (drop orphan entry, destroy backdrop, render bar)
```

Invariants:

1. **One backdrop per Theater Space:** every active `theater_entry` has a single borderless `#000000` `NSPanel` covering its display's full frame, created on that Space and never using `CanJoinAllSpaces`.
2. **Backdrop stays behind all normal windows:** window level is `NSNormalWindowLevel - 1`, so every normal window (level 0) and SketchyBar (`topmost=window`) sit above it, while wallpaper and desktop icons sit below it. It never becomes key/main, silently absorbs clicks, and `spacesd`'s `rebuild_windows()` skips its own `pid` so backdrops never count as user windows (`win_on_sid`, mirror drain, or destroy).
3. **Bar visibility is a pure function of visible Spaces:** for each display `d ∈ 1..g_ndisplays`, `d` is minimal iff its currently visible Space UUID is in the theater table.
   - When **0 displays** are in theater: all configured hideable widgets get `display=all` and `drawing=on` (`media.anchor` gets `display=all updates=on` without forcing `drawing=on`, preserving idle hiding).
   - When **some displays** are in theater and some are normal: all configured hideable widgets get `display=<csv of normal displays>` and `drawing=on` (`media.anchor` keeps `updates=on`, so `media_ctrl.sh` updates only affect normal displays).
   - When **all displays** are in theater: all configured hideable widgets get `drawing=off popup.drawing=off`, and `media.anchor` gets `display=0 updates=off popup.drawing=off` (`display=0` sets `associated_display=1`, matching no 1-based SketchyBar display so an in-flight `media_ctrl.sh` setting `drawing=on` cannot surface it on a Theater display).
4. **Centering handles aspect-ratio clamping:** set the focused window's frame to `(dx, dy + bar_height, dw, dh - bar_height)` through Accessibility, writing the size before and after the position so macOS does not clamp it against screen edges; read the actual `(aw, ah)` from the window server and move the window, without writing its size, to `(dx + (dw - aw)/2, dy + bar_height + ((dh - bar_height) - ah)/2)`; run four generation-gated settle passes 120 ms apart, because the frame read trails the resize, and to catch asynchronous aspect-ratio snaps in `mpv`.

## 4. Configuration & control protocol

- `config.default.json`: adds `hotkeys.theater` (default `"shift + alt - f"`).
- `scripts/render-skhdrc.sh`: renders `hotkeys.theater` as `<hotkey> : ~/.config/kuukan/spacesd/bin/spacesd -m theater`; `skhd/skhdrc` regenerated via `--default`.
- `spacesd/src/config.c`: extends `kuukan_config` with `bar_height` (default `39`), widget enable flags (`w_battery`, `w_volume`, `w_cpu_ram`, `w_theme`, `w_okiro`, `w_media`, defaulting `true`), and `todos[]` item IDs (`widgets.todos[].id`) so bar hiding respects user overrides in `~/.config/kuukan/config.json`.
- `spacesd -m theater`: toggles theater mode on the active Space (`SLSGetActiveSpace`, without collapsing display 2 to primary); refused on a native fullscreen Space, which goes away with its window. `spacesd -m status` reports `theater=<count>` in the header and `theater=1` on active Theater spaces.

## 5. Verification

- `make test`: `spacesd/tests/test.c` covers `yabai_parse_window_detail`, `center_rect`, theater state table add/remove/prune, per-display bar visibility planning, and config parsing of `bar.height` / `widgets.*`; `spacesd/tests/replay_test.c` replays single- and dual-display theater toggles, space switches, space destroy pruning, and bar recovery.
- `scripts/proofs/theater-mode.sh`: exercises `shift+alt+f` in the agent VM with a real window, verifying maximize+centering below the bar, black backdrop pixel coverage behind the transparent bar and margins, click absorption without defocusing the window, SketchyBar widget hiding/keeping, per-Space isolation across `alt+1`/`alt+2`, and toggle-off frame restoration.
- Out of VM reach (host-only checks): live `mpv` aspect-ratio snapping on macOS, dual-display independent theater bar routing, hardware notch blending, and `media-control` playback updates.
