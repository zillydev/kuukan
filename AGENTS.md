# kuukan (desktop config and spacesd)

macOS desktop environment: `sketchybar/` (bar config and plugins), `yabai/` (`yabairc`, helpers), `skhd/` (default hotkeys), `config.default.json` (overlaid by `~/.config/kuukan/config.json`), `tools/spacelink/` (SpaceLink default-browser link router; `docs/specs/2026-12-05-spacelink-design.md`), and `spacesd/`, the C99 daemon that owns all space policy (`docs/specs/2026-08-30-spacesd-design.md`, operational invariants in `docs/spacesd-invariants.md`). Change space behaviour in `spacesd/`, not in shell scripts or `sketchybarrc`.

The live desktop runs this repo's **main checkout**: `~/.config/sketchybar`, `~/.config/yabai`, `~/.config/kuukan/spacesd`, and `~/.config/kuukan/config.default.json` symlink to it, and launchd's `dev.zilly.spacesd` runs `spacesd/bin/spacesd` from it. Never edit files in the main checkout (workbench hooks block Edit/Write there and enforce squash-only commits on `main`). `spacesd/makefile` refuses to build the live binary without `DEPLOY=1` and the `spacesd-selfsign` cert, and `scripts/live.sh`, `make install`, `make apply`, and `make dev-guided` refuse agent shells at runtime.

## Commands

Run `make` (default goal `help`) for the full list.

| Command | Role |
|---|---|
| `make lint` | `scripts/check`, `config.default.json` check, `skhd/skhdrc` sync diff, `bash -n`, `shellcheck -S warning`, `spacesd check`, Swift `-typecheck -warnings-as-errors`, `FEATURES.md` proof links |
| `make test` | `lint`, `build`, `check_test.py`, `spacelink-test`, `user_config_test.sh`, `spacesd` unit, mirror/render replay and fake-desktop tests (ASan+UBSan), `render_skhdrc_test.sh`, `live_test.sh`, `skhd_link_test.sh`, `land_test.sh`, `setup_codesign_test.sh` |
| `make build` / `make clean` | Incremental compile of bar helpers (`appearance`, `bt_battery`), SpaceLink, and the VM tools `guestinput` and `virtualdisplay` (`bt_battery` holds a Bluetooth TCC grant; `clean` leaves it and live `spacesd` untouched) |
| `make -C spacesd bin/spacesd` | Build and sign `spacesd` in a worktree (`spacesd/scripts/setup-codesign.sh` recreates `spacesd-selfsign`) |
| `make agent` / `make stop` / `make proofs` | Start/stop this checkout's headless tart macOS VM (`docs/agent-vm.md`) and replay `scripts/proofs/*.sh` |
| `make golden` | (Re)provision the shared `wm-golden` VM image (`docs/agent-vm.md`) |
| `scripts/land.sh <branch> (-m … \| -F …) [--todo id]` | From main checkout after user says "merge": locked squash-land (checks clean trees, rebase on `main`, stopped worktree VM), removes worktree/branch, closes todos, previews `make deploy` |
| **User-only:** `make dev-guided`, `make try BRANCH=x`, `make back`, `make deploy`, `make apply`, `make install` | Touch the user's screen or live Mac; never run by agents (agents may run `LIVE_DRY=1 scripts/live.sh ...` to preview steps) |

## Code, checks & workflow

- **Design Pass first** for bar layout or `spacesd` state changes: align on a short state table or `--bar` snap target (in git-ignored `screenshots/<branch>/`) before coding.
- **Checks before prose:** when a mistake can be caught mechanically, add a `[[rule]]` in `checks.toml` (tested in `scripts/tests/check_test.py`) rather than prose here.
- **Generated hotkeys:** whenever `config.default.json` or `scripts/render-skhdrc.sh` changes default bindings, regenerate with `scripts/render-skhdrc.sh --default -o skhd/skhdrc` (`make lint` enforces exact parity).
- **`spacesd/` discipline:** keep pure logic in `model.c`, keep operational invariants current in `docs/spacesd-invariants.md`, and cite upstream `yabai`/`sketchybar` file and line numbers on every private-API call.
- **Backlog:** manage bugs and features through `proj todo` (`proj todo claim <id>` when starting a worktree branch). Keep `docs/specs/` updated to current code state on the same branch.

## Definition of done & hand-off

1. Run `make test`.
2. Exercise the change in the hidden agent VM (`scripts/agent-app.sh start`/`sync`, `scripts/ui`, `scripts/agent-app.sh logs`; full reference in `docs/agent-vm.md`), inspect snaps, add/update a proof in `scripts/proofs/` + `FEATURES.md` for user-facing behaviour, run `make proofs`, and stop your VM (`make stop`).
3. Report in two buckets: **Verified mechanically** (tests, proofs, snap paths) and **What only the user can check** (items out of VM reach, listed in `docs/agent-vm.md`).
4. **Guided hand-off (default):** give the user `make -C <repo>/worktrees/<branch> dev-guided` and walk one step per message while watching via `scripts/ui` (`make -C <same path> stop` closes it).
5. **Live hand-off (only when needed or asked):** give `make -C <repo> try BRANCH=<branch>`, paste `LIVE_DRY=1 scripts/live.sh try <branch>` output so they know what restarts, and note `make -C <repo> back`.
6. **After the user says "merge":** run `scripts/land.sh <branch> -m "<subject>" -m "<body>" [--todo <id>]` from the main checkout and give the user `make -C <repo> deploy` (until it runs, live configs are new while `spacesd` is still old).
