# The agent VM

Every checkout's hidden agent copy (`scripts/agent-app.sh`) is a headless tart macOS 27.0 VM (`wm-<hash>`, state in `/tmp/devkit-kuukan<hash>/`) cloned from `wm-golden` with SIP off and `-arm64e_preview_abi`, so yabai's scripting addition loads in its Dock just like on the host. It runs this checkout's configs, SpaceLink, and `spacesd` (built for the VM in a worktree, taken as is in the main checkout) with the host's `yabai`, `sketchybar`, and `skhd` binaries, plus a copy of Microsoft Edge locked signed-out by managed prefs and fixture todo lists from `fixtures/obsidian/` (real Obsidian notes never enter the VM).

No window (except in `make dev-guided`, which refuses agent shells) and no VNC; the host cannot reach the guest over the network, so commands go through a shared-folder mailbox (`scripts/vm/runner.sh`). Nothing in the VM touches the host's bar, pointer, keyboard, or windows. Because tart's NAT gives outbound internet, never sign in to any real account inside the VM.

## Daily use & driving the VM

- **Lifecycle (`scripts/agent-app.sh`):** `start [--wait S] [--keep] [--window] | sync | restart | stop [--keep] | status | logs [svc] [n] | paths | clean`. `sync` re-stages configs/binaries and restarts all 4 services in ~3 s (the fast edit loop). `status` also lists every running VM with checkout path and idle time.
- **Driving & inspecting (`scripts/ui`):**
  - `snap [--bar] [name]` — prints the host PNG path (`--bar` crops to the bar + popups under it so text stays legible). It clears that path first and fails if no new PNG arrives; right after a `sync` it can take up to 10 s, until the guest's capture service (`replayd`) is back.
  - `key CHORD` (e.g. `key alt+1`), `click X Y`, `rclick X Y`, `move X Y`, `drag X1 Y1 X2 Y2`, `bar-click ITEM`.
  - `bar --query ITEM`, `yabai query --spaces`, `spacesd status`, `run CMD`, `logs [svc] [n]`, `dialog` (names a macOS system dialog that is up; `scripts/prove` fails a proof that ends with one).
  - `until [--timeout S] CMD` — polls inside the guest in one mailbox round trip; proofs must use `until`, never `sleep` (`checks.toml` enforces this).
- **Second display:** `scripts/ui run 'nohup virtualdisplay 3440 1440 >/tmp/virtualdisplay.log 2>&1 &'` attaches a virtual one (`tools/virtualdisplay.m`, staged in the guest's `PATH`, refuses to run outside a VM); `scripts/ui run 'pkill -x virtualdisplay'` unplugs it. The primary display is `1024x768` (2048x1536 pixels at 2x) on its own and `1512x982` while the virtual one is attached.
- **Proof suite (`make proofs` / `scripts/prove [--wait S] [name...]`):** resets the virtual display, windows, extra spaces, user config, and SpaceLink `LSHandlers` between proofs, runs each script with a timeout (`PROOF_TIMEOUT_S`, default 180 s), checks all 4 services stayed up, saves a snap as `proofs/<name>.png` (a proof without a fresh one fails; `proof-<name>` in `shots/` is reserved for it) and (on failure) timestamped log+snap with all 4 service logs, and stops a VM it started on `EXIT`/`HUP`/`INT`/`TERM`. One run at a time per checkout: a second one fails at once, or with `--wait S` waits for the first to finish.
- **okiro:** the VM has no `okiro` daemon until `scripts/proofs/okiro.sh` copies in the host build (`OKIRO_BIN`, the workspace's `scratch/okiro`, `~/.local/bin`, then `PATH`) behind a `~/.local/bin/okiro` wrapper that sets `OKIRO_SOCKET`, so bar clicks and the daemon share `/tmp/okiro-proof.sock`. The daemon runs with `OKIRO_DRY_PMSET=1 OKIRO_NO_SOUND=1`, and `OKIRO_CONFIG`, `OKIRO_STATUS_FILE` (the JSON snapshot the proof reads), `OKIRO_LID_FILE` and `OKIRO_SOUND_LOG` point into `/tmp/okiro-proof-*`; the proof removes all of it when it ends.
- **Slots, locking & timeouts:** Apple allows at most two running macOS VMs (4 GB each). `agent-app.sh start` and `provision-golden.sh` serialize slot/clone claims through `/tmp/devkit-kuukan-vm.lock`, `sync` serializes per-VM staging through `$STATE/vm.lock`, and `scripts/prove` holds `$STATE/prove.lock` from before it starts the VM until after it stops it. A lock whose holder died is reclaimed. Pass `--wait S` when both slots are busy; never stop another session's VM. Stop yours when done (`make stop`); an idle headless VM stops itself after 30 minutes (`AGENT_IDLE_MIN`, 0 to disable; guided windows never auto-reap). A guest command that overruns its timeout is killed by process group and returns 124 without wedging the mailbox.
- **`explore-app` kit mapping:** `scripts/ui logs` works; there is no `scripts/seed` (only `fixtures/obsidian/`) and no `ui resize` (the guest display is `1024x768`; its size changes only while a second display is attached, see above).

## Out of VM reach (host-only checks)

- Name dialogs of `alt+n` and `alt+r` (need an Automation grant; `scripts/ui spacesd create NAME` and `rename NAME` exercise the daemon path).
- Physical second display (cable flap, power-on re-enumeration, sleep). `virtualdisplay` covers a clean connect, mirroring, sends and a clean disconnect, and `spacesd/tests/replay_test.c` covers flap logic offline.
- Display notch (`q`/`e` items sit centre in the VM).
- Trackpad gestures, Bluetooth and battery hardware, `media-control` (host Homebrew script), and the theme switcher (runs the user's "Toggle Appearance" Shortcut).

## Rebuilding wm-golden from nothing

Only needed if `wm-golden` is gone (`tart list`). About 45 minutes, mostly downloads; nothing appears on the host's screen.

1. `brew install cirruslabs/cli/tart`.
2. `tart clone ghcr.io/cirruslabs/macos-golden-gate-vanilla:27.0 wm-golden` (29 GB download; user `admin`, password `admin`). Use the guest version yabai supports: 27.2 changes the Dock.
3. SIP, in recovery: `tart run wm-golden --recovery --no-graphics --vnc-experimental` prints a `vnc://` URL (never drop `--no-graphics`: it opens Screen Sharing on the host). Drive it with vncdotool (`pip install vncdotool` in a venv; `vncdo -s 127.0.0.1::PORT -p PASSWORD capture x.png`, `move X Y click 1`, `type`, `key enter`), screenshotting before each click: Options → Continue → Utilities → Terminal → `csrutil disable`, `y`, password `admin`, then `shutdown -h now`. Keep VNC connections few: the VZ VNC server crashes tart on some connects.
4. The mailbox, once by hand: boot `tart run wm-golden --no-graphics --vnc-experimental --dir="agent:/tmp/devkit-kuukan-golden/share"` with `scripts/vm/runner.sh` copied into that share, open Terminal from the Dock over VNC and run `bash "/Volumes/My Shared Files/agent/runner.sh"`. Then, through the mailbox (`source scripts/vm/lib.sh; SHARE=/tmp/devkit-kuukan-golden/share; guest_exec 60 <<<'…'`):
   - `echo admin | sudo -S nvram boot-args=-arm64e_preview_abi`
   - TCC Accessibility and Screen Recording for `/bin/bash` (the runner's process; see `provision-golden.sh` for the sqlite insert)
   - then `sudo shutdown -h now` from inside the guest (a host `tart stop` can lose the boot-args).
5. `make golden`: installs LaunchAgent, passwordless sudo, fonts, Command Line Tools for `python3`, menu bar/Dock autohide, input grants, and the host's `/Applications/Microsoft Edge.app`. It is idempotent, acquires the VM slot lock, and writes `provision-golden.sh`'s hash to `~/.agent-golden` so `start` warns on drift.

## Checking a golden image

Run `make agent && make proofs` from any checkout, then inspect the resulting PNGs.
