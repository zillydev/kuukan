# spacesd — native space-policy daemon

Status: built and live (C99, `spacesd/`). Operational/protocol invariants and upgrade checklists live in [docs/spacesd-invariants.md](../spacesd-invariants.md) — treat that file as the single source of truth for SA opcodes, Accessibility/signing rules, and display-flap edge cases.

## 1. Summary

spacesd is a single launchd-supervised daemon that owns all space policy: space names, primary/mirror pairing across displays, the selected-space highlight, optional session badges, app badges, and focus/create/destroy/move/rename/send/app coordination. It observes the window server directly through SkyLight, optionally watches a session-status file through kqueue, reads pinned apps and colours from `~/.config/kuukan/config.json`, issues actions to yabai over its socket and to yabai's scripting addition over the SA socket, and pushes rendering to stock SketchyBar over the CLI wire protocol.

**Goals:** event-driven everything (no polling loops on any user-visible path); highlight ≤ 10 ms behind the space switch; badge updates ≤ 50 ms behind a session-status write; mirror corrections that can never undo a user action; space identity keyed by UUID so index shifts stop requiring bookkeeping; zero forks on any hot path; stock upstream yabai and SketchyBar, no forks of either.

**Non-goals:** window tiling (yabai's job), drawing pixels (SketchyBar's job), replacing the scripting addition, multi-user, creating bar items (sketchybarrc creates them; spacesd sets properties of `space.N` and the configured pinned `app.*` items).

## 2. Context and measured problems

Established empirically in the 2026-08-23/30 sessions, against the shell pipeline spacesd replaced:

| Problem | Root cause | Mitigation before spacesd |
|---|---|---|
| Highlight lag was 89 ms avg | shell renderer forked per event; 2 yabai queries per pass | C `mach_helper` helper → 8.6 ms, but coupled to sketchybar's undocumented env serialization (forced the brew pin) and split-brain with the script via `/tmp/sketchybar_space_rest` |
| Badges up to 2 s stale | `spaces_render.sh` polled on a 2 s timer | none |
| 1-in-5 double-tap misfire | `mirror_focus.sh` was async shell racing other shells; settle-sleep + mkdir lock + staleness guards could not cancel an in-flight correction | narrowed, not fixed |
| 90-line destroy, `rebuild_mirror.sh` existing at all | names and pairs keyed by mission-control index, which shifts on create/destroy/move | optimized (600 ms → 40 ms at 20 spaces) but conceptually unchanged |
| Helper unsupervised | started with bare `&` | launchd agent + self-re-registration |

Hard constraints verified: yabai signals can only fork/exec (`event_signal.c`), so no external process can get push events *from yabai*, but SkyLight pushes to any client, which is how sketchybar itself learns of space changes. yabai requires "Displays have separate Spaces". Mission Control transitions cost 27–700 ms wall time; nothing in this design changes that floor.

## 3. Architecture

```
  SkyLight notifications ────┐             ┌─ mach msg (CLI wire) ──► SketchyBar (stock): paints space.N and app.* items
  (SLSRegisterNotifyProc     │             │
   1327/1328 + NSWorkspace   ├─► spacesd ──┼─ unix socket ──────────► yabai (stock): focus/create/move/display
   fallback, CGDisplay cb)   │  one        │   [4-byte len][argv\0…]
  kqueue: session-status.json│  CFRunLoop, ├─ SA socket ────────────► yabai scripting addition in Dock.app:
  timers: 5 s sweep, 1 s Dock│  all state  │   [int16 len][op][args]   space switch/destroy, window move/order
   badge poll (bg queue) ────┘             └─ Accessibility ────────► app activation (app command), Dock badges
                ▲
   control socket: spacesd -m focus/send/maximize/snap/center/fullscreen/app/create/destroy/move/rename/mirror/repaint/status/axprompt/version
                   (skhd, sketchybarrc click scripts, prompt scripts, user)
```

Division of danger: yabai's scripting addition does the window-server mutation inside Dock.app, and SketchyBar draws. spacesd observes through SkyLight and acts through those two: the yabai socket for focus-type actions, and the SA socket directly for operations that must not steal focus or that must target a space by id rather than by yabai's index (§7, §8). It also uses the documented Accessibility API to activate apps and set window frames, which needs the Accessibility grant (`status` reports `ax=0|1`).

## 4. Interfaces

**4a. SkyLight in (events + queries).** `SLSMainConnectionID()` once; `SLSRegisterNotifyProc(cb, 1327/1328, NULL)` for space changes (sketchybar `sketchybar.c:223-226`); public `NSWorkspaceActiveSpaceDidChangeNotification` + `ActiveDisplayDidChange` registered in a small `.m` shim as belt-and-braces (pattern: sketchybar `workspace.m`); `CGDisplayRegisterReconfigurationCallback` (public) for display add/remove; `NSWorkspaceDidWakeNotification` for post-sleep resync. Events are only delivered under `RunApplicationEventLoop`; a bare `CFRunLoopRun` never receives them. Queries: `SLSCopyManagedDisplaySpaces` (per-display ordered space list with `id64`/`uuid`/`type`, type 4 being a window's native fullscreen space (§5): UUID, display, and MC index by position in one call), `SLSManagedDisplayGetCurrentSpace` (visible space per display), `SLSSpaceGetType` (guards destroy). Window→space: `SLSWindowQueryWindows`/iterator APIs with the suitability tag constants copied verbatim from sketchybar `app_windows.c`; owner app name via `SLSGetWindowOwner` pid → `NSRunningApplication.localizedName`. These calls are unprivileged.

**4b. SketchyBar out (rendering).** The CLI wire protocol: NUL-separated args with trailing NUL, sent as one Mach OOL descriptor to bootstrap name `git.felix.sketchybar` (BAR_NAME env respected). This is the protocol the `sketchybar` binary speaks, the stable surface; the `mach_helper` env-blob format is not used. spacesd builds the NUL-separated buffer directly, so labels with spaces or quotes need no quoting. Sends are fire-and-forget; on send failure, mark bar-down, retry with 1 s backoff, full repaint on first success. A full resync also sends `--trigger space_change`, because sketchybar recomputes each space item's display only in its space-change handler. Re-check sketchybar's `mach.c` before upgrading it.

**4c. yabai out (actions).** Unix socket `/tmp/yabai_$USER.socket`. Wire (verified from `yabai.c:55-100`): `[int32 length][args NUL-separated][trailing NUL]` where length counts everything after the prefix; then `shutdown(SHUT_WR)`; read reply until EOF; a reply starting with `FAILURE_MESSAGE` `"\x07"` is an error. One connection per command. spacesd sends mutations (`space --focus N`, `space --create`, `space --move N`, `space N --display D`, `window W --space N`) and queries only what SLS cannot answer: the focused window, and whether yabai's own lists are up to date. yabai resolves `N` through its own space list, which lags a display change, so every index-based call is preceded by `yabai_agrees(i)`: `query --spaces --space N` must return the expected UUID (retried 8 × 100 ms), else the action is refused. On `ECONNREFUSED`/`ENOENT` (yabai restarting) the action fails, is logged, and is not queued.

**4d. ccm in (badges).** `~/.config/claude-code-manager/session-status.json`, watched via permanent kqueue vnode sources on both the containing directory (for atomic rename-replace, delete, and create) and the target file (for in-place writes), filtered by a `stat` signature (`dev`, `ino`, `size`, `mtimespec`) so unrelated sibling files do not reload and backed by `ccm_poll()` on the 5 s sweep. Parsed with vendored `jsmn.h`. Consumed per session: `state` (`"waiting"`, `"unread"`, `"running"`, `"background"`), optional `background: true`, and `window` (CG window id, the same id space as `SLSWindowIteratorGetWindowID`, so the join to spaces needs no yabai). Malformed or missing file ⇒ all badge counts zero, logged once per change.

**4e. Scripting addition & Accessibility out.** Dock-side mutations (`0x02` space switch, `0x04` destroy, `0x10` window order, `0x13` window-to-space) go directly over `/tmp/yabai-sa_$USER.socket` by `sid`/`wid` to avoid yabai index lag; app activation, window frames and Dock badge reads use Accessibility (`sls_window_ax_focus`, `sls_window_ax_set_frame`, `sls_dock_badges`). Exact packet layouts, `spacesd-selfsign` / `DEPLOY=1` signing guards, and macOS 27 Accessibility settings live in [docs/spacesd-invariants.md](../spacesd-invariants.md).

## 5. Data model

In-memory, rebuilt from SLS at startup, on wake, and on any topology event; between events, updated incrementally.

- **Space table:** rows keyed by space UUID: `{uuid, cgs_id (id64), display, mc_index, is_visible, type, pair}`. `mc_index` is derived by position from `SLSCopyManagedDisplaySpaces` at each rebuild.
- **Fullscreen spaces:** macOS lists a native fullscreen window's space next to the space it came from. It keeps its row and `mc_index`, which yabai and SketchyBar count too, but it has no workspace number, name or mirror, and create, destroy, move, the orphan sweep and the connect count pass over it.
- **Pairs:** `primary_uuid ↔ secondary_uuid`. D1 spaces with `mc_index > PINNED` zipped against D2 spaces in order, fullscreen ones left out; empty when displays < 2. `PINNED = 1` (space 1 is the messaging space; excluded from numbering, naming, pairing, destroy and move). Pairs are persisted to `~/.config/spacesd/mirrors` (uuid pairs), so after an unplug/replug the leftovers macOS restores can be recognised as mirrors; while a connect or reconfiguration is in progress the file is not rewritten, only extended with each mirror the connect or `create` makes, and neither makes a mirror if the file cannot be read or saved. It is also left alone while some workspace lacks its mirror, a mirror has a name, or the space list is unclear, because pairs are derived from positions and the last good record is what identifies a mirror.
- **Mirror window snapshot:** which windows sit on each mirror and its primary, recorded with two displays on each sync and on the 5 s idle timer, from two lists that agree and a window scan that got an answer for every space (a failed one leaves the last snapshot), so a disconnect can drain mirror windows home and a display that comes straight back can return a window to its mirror. The workspace comes from the pair file, never from the position, `send` takes its window out of the snapshot, and a disconnect uses it up. A user's own space on display 2 has no workspace there, so an unplug leaves its windows with it.
- **Names:** `~/.config/spacesd/names`, `uuid=name` lines, written atomically (tmp+rename) on rename/create/destroy. Secondary spaces never get entries; they inherit the primary's name at render time. If the file is absent at startup and `~/.config/sketchybar/space_names` exists, its `index=name` lines are resolved to UUIDs once. Destroying a space through spacesd removes its entry. Entries of other spaces that are not listed stay, because macOS may only have them away (a display unplugged, spaces still being restored at login), until the 64-entry table is full; then a new name replaces the oldest of them.
- **Windows:** `{wid, space_uuid, pid, app_name}` from the iterator sweep; refreshed on space/topology events and on a 5 s idle timer (windows move without space events firing).
- **Session badges:** per-space `{waiting_count, unread_count, running_count, background_count}` = join of ccm sessions on `window` → windows table. Sessions with unknown windows are dropped.
- **App badges:** for named spaces whose name is a running app, the Dock icon's badge text, refreshed on the 5 s sweep. For configured `pinned_apps` with `bar: true` (`app.<id>` items), the Dock badges are polled every 1 s on a background queue (no push channel exists for StatusLabel changes) and matched in `papp.c`.

## 6. Rendering contract

spacesd owns properties of the existing items `space.2`…`space.22` and configured `app.<id>` items; sketchybarrc creates them. For each existing space with `mc_index > PINNED`, display number `N` counts display 1's spaces past the pinned one, fullscreen ones left out (mirrors borrow their primary's `N` and name; a fullscreen space shows `󰊓` instead of both):

- label: `"N"`, or `"N name"`; append ` 󰍡` when the app badge is `•`, or ` (X)` for a numeric badge; append status glyphs in priority order for each active category present on the space (or its mirror): ` 󰀨` (`waiting > 0`), ` 󰚩` (`unread > 0`), ` 󰒓` (`background > 0`). (`running` is indicated by colour only.)
- colors (`colors.h`): winning status colour by priority `waiting` (`yellow` `0xfff9e2af`) > `unread` (`blue` `0xff89b4fa`) > `running` (`green` `0xffa6e3a1`) > `background` (`teal` `0xff94e2d5`). Visible ⇒ bg winning status colour (else `mauve` `0xffcba6f7`), fg `base` (`0xff1e1e2e`); unselected ⇒ bg `surface0` (`0xff313244`), fg winning status colour (else `text` `0xffcdd6f4`). Pinned-app Dock badges use `peach` (`0xfffab387`). `background.drawing=on` always.
- Non-existent spaces' items are left untouched (they are `drawing`-hidden placeholders).

Renders are **diffed**: spacesd keeps the last-pushed value per item property and sends only changes, in one batched message per event. A full repaint (diff cache cleared) happens on startup, the `repaint` command, bar-send recovery and wake. sketchybarrc's last line runs `spacesd -m repaint`.

## 7. Actions and control protocol

Control socket `~/.config/spacesd/sock` (unix stream, same length-prefixed framing as yabai). The same binary is the client: `spacesd -m <cmd…>`. One request per connection; requests over 4096 bytes are rejected. Requests are read on their own queue and run in order on the main queue; a hotkey command that arrived over 1 s into a command that had not finished, or waited over 1 s with no command starting, is answered `err: dropped, …` instead of run (§9). Once 8 requests wait, further hotkeys are dropped too; `repaint`, `status` and `version` are always admitted. The client exits 75 (`EX_TEMPFAIL`) for a dropped request and 1 for any other error.

- `focus wN` / `focus I` — focus workspace `N` (the number on the bar, refused when display 1 has fewer) or the space with Mission Control index `I` on any display, and its pair; switch the near display first, then the far one (§8). skhd's `alt-N` passes `wN`; the space items' click scripts pass `I`, so an item on display 2 works.
- `send wN` / `send I` — move the focused window to that space's primary, or to its mirror when the window is already on the primary. When that crosses displays, move and shrink the window into the area under the bar if it does not fit. skhd's `shift-alt-N`, and `shift-alt-g` for the pinned space.
- `maximize` / `snap left|right` — give the focused window the whole area under the bar of its display, or the left or right half of it. The left half is the rounded-down one, so the halves meet at any width. A window that cannot take that frame, give or take a text cell, keeps its own and the reply is an error. skhd's `alt-f`, `alt-h` and `alt-l`.
- `center` — move the focused window to the middle of that area without resizing it, so a window with a fixed size works too; one larger than the area starts at its top left corner. skhd's `alt-c`.
- `maximize`, `snap` and `center` read the window server's frame, not yabai's, which is stale after a cross-display send. They refuse tiled and native-fullscreen windows, and a focused window on a space that is not visible. They keep no state: no earlier frame is restored later.
- `fullscreen` — take the focused window into native fullscreen, or out of it, through Accessibility's `AXFullScreen`. The reply comes before the Space animation ends. Refused for a window that has no native fullscreen, is pinned (it can still leave), is on a space that is not visible, or does not answer, as during the animation. If the window is the one in Theater mode, that ends first. skhd's `fn-f`.
- `app <name>` — bring a pinned app's window forward on the pinned space: z-order top through SA `0x10`, then AX activation, re-claimed until the app is front and its window on top (about 450 ms, condition-gated). Without Accessibility it falls back to the window-server calls (on top, not focused). skhd's `alt-s/d/b/a/v` and the `app.*` click scripts.
- `create [name]` — yabai create on D1 (the one unknown sid in two lists running; refused if that is unclear), optional name stored by UUID, focus it; with two displays, create the D2 mirror and record it at once. If the pair file cannot be read or saved, the workspace comes without a mirror, and the next connect after the file is writable makes it. The name prompt is `scripts/create_prompt.sh`, outside the daemon.
- `send`, `destroy`, `move` and `rename` find their workspace in two space lists that agree and are refused while the lists do not. The last three are also refused while the displays have traded places.
- `destroy` — resolve the current space to its primary; refuse `mc_index ≤ PINNED`; switch both displays off the pair via SA `0x02` (instant, no animation); destroy the primary first by sid through SA `0x04` (aborting without touching the mirror or pruning the name if primary survives); once primary is gone, prune the name, drain any windows of the mirror on record for it onto the landing space (fitted to its display as in `send`), destroy the mirror once it is empty (one that survives is left to the orphan sweep), resync, and restore keyboard focus to a windowed half of the landing pair.
- `move left|right` — swap the primary with its neighbour (names travel with UUIDs), mirror follows. Each display shows another space for the moment its own moves, because yabai's payload crashes Dock when it moves a visible space; then the pair is shown again and its windowed half focused.
- `rename <name>` — store by UUID. The reply says so when the file cannot be saved; the 5 s sweep tries again. Prompt: `scripts/rename_prompt.sh`.
- `mirror connect|disconnect` — the mirror lifecycle, run automatically from the display reconfiguration callback (§9); the command exists for manual recovery.
- `repaint`, `status` (space table, pairs, badges, `ax=`), `axprompt` (re-register for Accessibility), `version`.

## 8. Mirror correction

With two displays, the visible pair must stay matched. On a space-change event spacesd updates visibility and renders (the ≤ 10 ms highlight path), then `mirror_check` compares the two visible spaces. If they are not a pair, and neither is a fullscreen space, it switches the *other* display to the pair of the space on the active display through SA `0x02`. That opcode changes only what the far display shows, never input focus, so a correction cannot undo a user action and needs no settle delay, generation counter or cursor warp. Recursion terminates on state: the switch emits an SLS event, the next check sees a matched pair and does nothing. Both displays sync 49–72 ms after `alt-N`.

`focus` uses the Dock switch (`yabai -m space --focus`) only on the half of a pair that has windows, and the raw SA switch for the other. A Dock switch to an empty space makes macOS restore focus to the most recently used app anywhere and pull that app's display to its space. Any new switch path must keep this invariant.

Acceptance (gate G5): 20 single switches → 100 % land + sync; 10 rapid double-taps (2nd within 0.3 s) → 100 % land on the second target, sync within 1.5 s; no correction ever moves the display the user last acted on.

## 9. Robustness

- **launchd:** `launchd/dev.zilly.spacesd.plist.in` (rendered by `make install` / `scripts/live.sh` with the checkout's `spacesd/bin/spacesd` path), `RunAtLoad` + `KeepAlive`, `ThrottleInterval 5`, logs to `/tmp/spacesd.{out,err}.log`. Crash ⇒ restart ⇒ rebuild from SLS ⇒ full repaint. A changed plist needs `bootout`/`bootstrap`; `kickstart -k` does not re-read it.
- **SketchyBar restart/reload:** send failure flips bar-down + backoff; sketchybarrc's last line calls `repaint`. Both paths are idempotent.
- **yabai hang:** a yabai that accepts a command and does not answer costs the main queue one 5 s query timeout per action, and every other yabai-socket call in the next 2 s fails at once. yabai runs a command even after its sender gave up, so each command follows a query that a hung yabai fails, and commands themselves get 15 s. Between actions the highlight and badges keep working. Hotkeys pressed once an action has hung for over 1 s, or left waiting that long, are dropped, not run late on whatever workspace is current by then; `repaint` and `status` still run.
- **yabai restart:** observation is unaffected (SLS). yabai-socket actions fail visibly and are not queued; SA actions wait up to 2 s for the SA socket.
- **Display changes:** reconfiguration callbacks are debounced 1.5 s trailing and sequence-gated, so a plug-then-power-on flap (connect → remove → connect within ~10 s) is one decision, taken only on two lists that agree; a 2→2 event re-runs an idempotent connect. On disconnect, every mirror is drained onto its primary and destroyed only once confirmed empty, else deferred. An unplug ends a connect that is still running. `sweep_orphan_mirrors` destroys an empty, unnamed, surplus D2 space only if the pair file records it as the mirror of a workspace that has been missing for 2 s, never during a connect or reconfiguration. If recorded mirrors are on display 1 and their primaries on display 2, the displays traded places and a connect changes nothing.
- **Sleep/wake:** full rebuild + repaint on `DidWake`.
- **Single display:** pairing empty, correction dormant, everything else identical; the daily-driver case never depends on mirror code paths.
- **Logging:** stderr with timestamps; every yabai and SA action, every correction, every rebuild and layout snapshot around disconnects; near-zero output in steady state.

## 10. Layout and build

```
spacesd/
  src/spacesd.c        entry point, event plumbing
  src/control.c/.h     control socket server (reads requests off the main queue, drops stale ones) and client
  src/model.c/.h       pure data structures, pairing, formatting, neighbor selection
  src/state.c/.h       live SLS/yabai state tables, names persistence, Dock badge refresh
  src/render.c/.h      diffed space-item rendering and pinned-app badge poller
  src/mirror.c/.h      multi-display mirroring, sync/resync, display reconfig lifecycle
  src/actions.c/.h     control command handlers (focus, send, app, create, destroy, move, rename, maximize, snap, center, fullscreen, theater, pin, status)
  src/autofocus.c/.h   active-app window-close/minimize auto-focus to topmost remaining window on active Space
  src/skylight.c/.h    SLS externs + notification/query/window-iterator wrappers, AX observer/focus, Dock badges
  src/workspace.m/.h   NSWorkspace observers (space/wake/app lifecycle) + backdrop panels + app-name-for-pid
  src/bar.c/.h         sketchybar wire sender
  src/yabai_ipc.c/.h   yabai socket client, SA socket sender, and jsmn query parsers
  src/ccm.c/.h         kqueue watcher + jsmn parse
  src/config.c/.h      JSON config loader (pinned apps, palette, session status path)
  src/reload.c/.h      applies the config at startup and on repaint, session-status watch included
  src/papp.c/.h        pinned-app badge matching
  src/proc.c/.h        PID/executable lookup for app claiming
  src/file.c/.h        all-or-nothing replacement of the names and mirrors files
  src/colors.h         space and pinned-app palette and colour policy
  vendor/jsmn.h
  tests/test.c         unit & config/JSON contract tests (ASan+UBSan, make test)
  tests/replay_test.c  virtual-clock mirror.c, render.c & autofocus.c replay tests (ASan+UBSan, make test)
  tests/control_test.c control socket tests with a hung command and a virtual clock (ASan+UBSan, make test)
  scripts/             create/rename prompts, setup-codesign.sh
  launchd/dev.zilly.spacesd.plist.in
  makefile             clang -std=c99 -O2 -Wall -Wextra -Werror; signs with spacesd-selfsign when present
```

launchd runs `spacesd/bin/spacesd` from this repo's main checkout, so building there deploys: the makefile refuses to build the path the installed LaunchAgent plist names without `DEPLOY=1`, and `DEPLOY=1` refuses to build without `spacesd-selfsign` in `login.keychain-db`. Feature work builds and runs in a worktree's agent VM instead (`AGENTS.md`). Every private-API usage carries a comment citing the reference file/line it was copied from, so macOS-drift fixes can be diffed against upstream mechanically.

## 11. Verification gates & risks

- **Unit & replay tests (`make -C spacesd test`):** pure model/JSON/config contract tests (`tests/test.c`) plus deterministic virtual-clock replay tests (`tests/replay_test.c`) for `render.c` and `mirror.c` (hotplug, yabai lag, cable flap debounce, disconnect drain/defer, orphan sweep), compiled under ASan + UBSan.
- **Agent VM proofs (`make proofs`):** end-to-end single-display focus, create/rename/move/destroy, pinned-app activation, and config override verification on real macOS 27.
- **Host-only verification:** physical second-display plug/unplug and double-tap sync (cannot run in the single-display VM).
- **Operational risks:** SLS drift on macOS majors, yabai SA opcode renumbering, notification code 1327/1328 changes, and Accessibility grant loss (`ax=0` in `status`, warned on restart by `scripts/live.sh`). See [docs/spacesd-invariants.md](../spacesd-invariants.md) for upgrade checks.

## 12. Resolved decisions

Language C99 (toolchain stability + verbatim reference reuse). Names keyed by UUID at `~/.config/spacesd/names`, migrated once from the old index-keyed file. Item creation stays in sketchybarrc. Name prompts stay in thin scripts outside the daemon. Mirror correction goes through the SA's focus-free space switch, immediately, with no settle timer. Pairs are persisted so post-replug leftovers can be recognised. App badges come from the Dock's AX tree. Control socket framing mirrors yabai's. The `mach_helper` mechanism is retired.
