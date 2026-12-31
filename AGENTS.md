# kuukan (desktop config and spacesd)

macOS desktop environment: `sketchybar/` (bar config and plugins), `yabai/` (`yabairc`, helpers), `skhd/` (default hotkeys), `config.default.json` (overlaid by `~/.config/kuukan/config.json`), `tools/spacelink/` (SpaceLink default-browser link router; `docs/specs/2026-12-05-spacelink-design.md`), and `spacesd/`, the C99 daemon that owns all space policy (`docs/specs/2026-08-30-spacesd-design.md`, operational invariants in `docs/spacesd-invariants.md`). Change space behaviour in `spacesd/`, not in shell scripts or `sketchybarrc`.

The live desktop runs this repo's **main checkout**: `~/.config/sketchybar`, `~/.config/yabai`, `~/.config/kuukan/spacesd`, and `~/.config/kuukan/config.default.json` symlink to it, and launchd's `dev.zilly.spacesd` runs `spacesd/bin/spacesd` from it. Never edit files in the main checkout (`ccm` guards block edits there and direct commits on `main`). `spacesd/makefile` refuses to build the live binary without `DEPLOY=1` and the `spacesd-selfsign` cert, and `scripts/live.sh try`/`back`, `make install`, `make apply`, and `make dev-guided` refuse agent shells at runtime.

## Commands

Run `make` (default goal `help`) for the full list.

| Command | Role |
|---|---|
| `make lint` | `scripts/check`, `config.default.json` check, `skhd/skhdrc` sync diff, `bash -n`, `shellcheck -S warning`, `spacesd check`, Swift `-typecheck -warnings-as-errors`, `FEATURES.md` proof links |
| `make test` | `lint`, `build`, `check_test.py`, `spacelink-test`, `user_config_test.sh`, `okiro_test.sh`, `todo_test.sh`, `prove_test.sh`, `proof_roots_test.sh`, `spacesd` unit, mirror/render replay and fake-desktop tests (ASan+UBSan), `render_skhdrc_test.sh`, `live_test.sh`, `skhd_link_test.sh`, `land_test.sh`, `setup_codesign_test.sh` |
| `make build` / `make clean` | Incremental compile of bar helpers (`appearance`, `audio_volume`, `bt_battery`), SpaceLink, and the VM tools `guestinput` and `virtualdisplay` (`bt_battery` holds a Bluetooth TCC grant; `clean` leaves it and live `spacesd` untouched) |
| `make -C spacesd bin/spacesd` | Build and sign `spacesd` in a worktree (`spacesd/scripts/setup-codesign.sh` recreates `spacesd-selfsign`) |
| `make agent` / `make stop` / `make proofs` | Start/stop this checkout's headless tart macOS VM (`docs/agent-vm.md`) and replay `scripts/proofs/*.sh` |
| `make golden` | (Re)provision the shared `wm-golden` VM image (`docs/agent-vm.md`) |
| `make deploy` (from the main copy) | Apply `main` to the live desktop after a user-approved merge (rebuilds/restarts only what changed; run automatically by the agent after landing, never before the user says "merge") |
| `scripts/land.sh <branch> (-m … \| -F …) [--todo id] [--no-deploy]` | Squash-land from the main copy (delegates to `ccm repo land` in a space, or squashes directly in a standalone checkout; checks clean trees, rebase on `main`, stopped worktree VM), closes todos via `ccm todo done`, and runs `make deploy` unless `--no-deploy` |
| **User-only:** `make dev-guided`, `make try BRANCH=x`, `make back`, `make apply`, `make install` | Touch the user's screen or unmerged/local live config; never run by agents (agents may run `LIVE_DRY=1 scripts/live.sh ...` to preview steps) |

## Code, checks & workflow

- **Design Pass first** for bar layout or `spacesd` state changes: align on a short state table or `--bar` snap target (in git-ignored `screenshots/<branch>/`) before coding.
- **Checks before prose:** when a mistake can be caught mechanically, add a `[[rule]]` in `checks.toml` (tested in `scripts/tests/check_test.py`) rather than prose here.
- **Generated hotkeys:** whenever `config.default.json` or `scripts/render-skhdrc.sh` changes default bindings, regenerate with `scripts/render-skhdrc.sh --default -o skhd/skhdrc` (`make lint` enforces exact parity).
- **`spacesd/` discipline:** keep pure logic in `model.c`, keep operational invariants current in `docs/spacesd-invariants.md`, and cite upstream `yabai`/`sketchybar` file and line numbers on every private-API call.
- **Backlog:** manage bugs and features through `ccm todo` (`ccm todo claim <id>` when starting a branch). Keep `docs/specs/` updated to current code state on the same branch.

## Definition of done & hand-off

1. Run `make test`.
2. Exercise the change in the hidden agent VM (`scripts/agent-app.sh start`/`sync`, `scripts/ui`, `scripts/agent-app.sh logs`; full reference in `docs/agent-vm.md`), inspect snaps, add/update a proof in `scripts/proofs/` + `FEATURES.md` for user-facing behaviour, run `make proofs`, and stop your VM (`make stop`).
3. Report in two buckets: **Verified mechanically** (tests, proofs, snap paths) and **What only the user can check** (items out of VM reach, listed in `docs/agent-vm.md`).
4. **Guided hand-off (default):** give the user `make -C <worktree> dev-guided` and walk one step per message while watching via `scripts/ui` (`make -C <same path> stop` closes it).
5. **Live hand-off (only when needed or asked):** give `make -C <main> try BRANCH=<branch>`, paste `LIVE_DRY=1 scripts/live.sh try <branch>` output so they know what restarts, and note `make -C <main> back`.
6. **After the user says "merge":** stop any running worktree VM (`make stop`), land the branch with `ccm repo land <dir> -m "<subject>"` and close finished todos (`ccm todo done <id>`), then run `make -C "$(ccm repo ls kuukan --path)" deploy` from the main copy (or run `scripts/land.sh <branch> -m "<subject>" [--todo <id>] [--no-deploy]` from the main copy, which handles both; pass `--no-deploy` on intermediate branches in a multi-branch batch) so the live desktop is updated automatically with nothing left for the user to run. Report what `deploy` rebuilt/restarted and any warnings (such as `ax=0` or `bt_battery`). Never run `make deploy` before the user says "merge".
