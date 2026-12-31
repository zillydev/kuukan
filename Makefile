PLUGINS := sketchybar/plugins
# Out of Spotlight's sight, so LaunchServices never learns of a checkout's build and hands it links meant for the
# installed ~/Applications/SpaceLink.app.
SPACELINK := build/SpaceLink.noindex/SpaceLink.app
SPACELINK_SRC := tools/spacelink/Routing.swift tools/spacelink/main.swift
SWIFT_FLAGS := -warnings-as-errors
OBJC_FLAGS := -O2 -fobjc-arc -Wall -Wextra -Werror
SHELL_SCRIPTS := $(shell git ls-files -co --exclude-standard -- '*.sh' 'sketchybar/sketchybarrc' 'yabai/yabairc' 'scripts/ui' 'scripts/prove')

.DEFAULT_GOAL := help

.PHONY: help build clean spacelink lint test agent stop proofs golden install apply try back deploy dev-guided

help:
	@printf '%s\n' \
	  'Build & verify:' \
	  '  make lint         repo policy checks, config/skhdrc diff, shellcheck, C & Swift syntax' \
	  '  make test         lint, unit tests (check_test, SpaceLink, spacesd), live.sh tests' \
	  '  make build        compile bar helpers, SpaceLink, and the VM'\''s tools (incremental)' \
	  '  make clean        remove build/ and spacesd/bin/test (keeps bt_battery & live spacesd)' \
	  'Agent VM (headless macOS copy):' \
	  '  make agent        start this checkout'\''s hidden agent VM' \
	  '  make stop         stop and delete this checkout'\''s agent VM' \
	  '  make proofs       replay scripts/proofs/*.sh against the agent VM' \
	  '  make golden       (re)provision the shared wm-golden VM image' \
	  'Deploy (after a user-approved merge):' \
	  '  make deploy       apply main to the live desktop after a merge' \
	  'User-only (touches your live screen or unmerged/local live config):' \
	  '  make dev-guided   open this checkout'\''s agent VM in a window on your screen' \
	  '  make try BRANCH=x check BRANCH out in the main checkout and apply it' \
	  '  make back         return the main checkout to main and apply it' \
	  '  make spacelink    install/update ~/Applications/SpaceLink.app' \
	  '  make apply        regenerate skhdrc, update SpaceLink, reload live services' \
	  '  make install      link ~/.config to this checkout and initialize config/launchd'

define REFUSE_AGENT_SHELL
	@if [ -n "$${CLAUDECODE:-}$${CLAUDE_CODE_SESSION_ID:-}$${CLAUDE_CODE_CHILD_SESSION:-}$${ANTIGRAVITY_AGENT:-}$${ANTIGRAVITY_CONVERSATION_ID:-}$${CODEX_SANDBOX:-}$${CODEX_CI:-}$${CODEX_THREAD_ID:-}$${OPENCODE:-}$${CURSOR_AGENT:-}$${T3CODE_THREAD_ID:-}" ]; then \
	  echo "kuukan: refusing to run 'make $@' from an agent shell (touches the live Mac); give this command to the user." >&2; \
	  exit 4; \
	fi
endef

clean:
	rm -rf build spacesd/bin/test spacesd/bin/replay_test

## Helpers the bar runs, SpaceLink, and the VM's input tool. Built only when the source is newer, so a binary that
## holds a TCC grant (bt_battery: Bluetooth) is not re-signed for nothing.
build: $(PLUGINS)/appearance $(PLUGINS)/audio_volume $(PLUGINS)/bt_battery $(SPACELINK) build/guestinput build/virtualdisplay

$(PLUGINS)/appearance: $(PLUGINS)/appearance.swift
	swiftc -O $(SWIFT_FLAGS) $< -o $@

$(PLUGINS)/audio_volume: $(PLUGINS)/audio_volume.swift
	swiftc -O $(SWIFT_FLAGS) $< -o $@

$(PLUGINS)/bt_battery: $(PLUGINS)/bt_battery.swift $(PLUGINS)/bt_battery.plist
	swiftc -O $(SWIFT_FLAGS) $< -o $@ -Xlinker -sectcreate -Xlinker __TEXT -Xlinker __info_plist -Xlinker $(PLUGINS)/bt_battery.plist
	codesign -fs - --identifier dev.zilly.sketchybar.bt-battery $@

# A 14.0 floor: swiftc's default, the build host's own version, is newer than the VM's and LaunchServices refuses it.
$(SPACELINK): $(SPACELINK_SRC) tools/spacelink/Info.plist
	@mkdir -p $@/Contents/MacOS
	cp tools/spacelink/Info.plist $@/Contents/Info.plist
	swiftc -O $(SWIFT_FLAGS) -target arm64-apple-macos14.0 $(SPACELINK_SRC) -o $@/Contents/MacOS/SpaceLink
	codesign -fs - --identifier dev.zilly.kuukan.spacelink $@
	@touch $@

## Install SpaceLink to ~/Applications when link_router.enabled is set, or update a copy already there.
spacelink: $(SPACELINK)
	@scripts/install-spacelink.sh $(SPACELINK)

build/spacelink-test: tools/spacelink/Routing.swift tools/spacelink/test/main.swift
	@mkdir -p build
	swiftc $(SWIFT_FLAGS) $^ -o $@

build/guestinput: tools/guestinput.swift
	@mkdir -p build
	swiftc -O $(SWIFT_FLAGS) $< -o $@

build/virtualdisplay: tools/virtualdisplay.m
	@mkdir -p build
	clang $(OBJC_FLAGS) $< -o $@ -framework Foundation -framework CoreGraphics

lint:
	@python3 -B scripts/check
	@jq empty config.default.json
	@scripts/render-skhdrc.sh --default | diff -u skhd/skhdrc - || { echo "skhd/skhdrc is out of sync with config.default.json; run scripts/render-skhdrc.sh --default -o skhd/skhdrc" >&2; exit 1; }
	@for f in $(SHELL_SCRIPTS); do bash -n "$$f" || exit 1; done
	@if command -v shellcheck >/dev/null; then shellcheck -S warning $(SHELL_SCRIPTS); \
	else echo "lint: shellcheck is not installed (brew install shellcheck), so the scripts were only parsed"; fi
	@$(MAKE) -C spacesd check
	@swiftc -typecheck $(SWIFT_FLAGS) $(PLUGINS)/appearance.swift
	@swiftc -typecheck $(SWIFT_FLAGS) $(PLUGINS)/audio_volume.swift
	@swiftc -typecheck $(SWIFT_FLAGS) $(PLUGINS)/bt_battery.swift
	@swiftc -typecheck $(SWIFT_FLAGS) tools/guestinput.swift
	@clang $(OBJC_FLAGS) -fsyntax-only tools/virtualdisplay.m
	@swiftc -typecheck $(SWIFT_FLAGS) -target arm64-apple-macos14.0 $(SPACELINK_SRC)
	@swiftc -typecheck $(SWIFT_FLAGS) tools/spacelink/Routing.swift tools/spacelink/test/main.swift
	@python3 -I -c 'import pathlib, re, sys; text = pathlib.Path("FEATURES.md").read_text(); missing = [m for m in re.findall(r"scripts/proofs/[A-Za-z0-9_.-]+\.sh", text) if not pathlib.Path(m).is_file()]; sys.exit("FEATURES.md cites missing proofs: " + ", ".join(missing)) if missing else None'

test: lint build build/spacelink-test
	python3 -B scripts/tests/check_test.py
	build/spacelink-test
	scripts/tests/user_config_test.sh
	scripts/tests/okiro_test.sh
	scripts/tests/todo_test.sh
	scripts/tests/prove_test.sh
	scripts/tests/proof_roots_test.sh
	scripts/tests/audio_volume_test.sh
	$(MAKE) -C spacesd test
	scripts/tests/render_skhdrc_test.sh
	scripts/live_test.sh
	scripts/tests/skhd_link_test.sh
	scripts/tests/land_test.sh
	scripts/tests/setup_codesign_test.sh

## The hidden agent copy: this checkout in its own headless VM (docs/agent-vm.md).
agent: build
	scripts/agent-app.sh start

stop:
	scripts/agent-app.sh stop

proofs: build
	scripts/prove

## Guided mode: this checkout's agent VM in a window, so the user tries a branch without switching their
## desktop while the agent watches through scripts/ui. The user's to run.
dev-guided: build
	@scripts/agent-app.sh stop >/dev/null
	scripts/agent-app.sh start --window

golden:
	scripts/vm/provision-golden.sh

## The live desktop runs the main checkout (scripts/live.sh). try/back switch it to an unmerged branch and
## back, so they are user-only; deploy applies main after a user-approved merge (user or agent).
try:
	@scripts/live.sh try "$(BRANCH)"

back deploy:
	@scripts/live.sh $@

## Apply ~/.config/kuukan/config.json changes (regenerates skhdrc, installs SpaceLink when enabled, reloads services).
apply:
	$(REFUSE_AGENT_SHELL)
	@scripts/render-skhdrc.sh -o "$$HOME/.config/kuukan/skhdrc"
	@scripts/check-skhd-link.sh "$$HOME/.config/kuukan/skhdrc"
	@$(MAKE) spacelink
	@yabai --restart-service
	@sketchybar --reload
	@skhd --reload
	@"$$HOME/.config/kuukan/spacesd/bin/spacesd" -m repaint >/dev/null 2>&1 || true

## Link ~/.config to this checkout, initialize ~/.config/kuukan/config.json, render the LaunchAgent plist, and
## install SpaceLink when link_router.enabled is set.
install:
	$(REFUSE_AGENT_SHELL)
	@$(MAKE) spacelink
	@mkdir -p "$$HOME/.config/kuukan" "$$HOME/Library/LaunchAgents"
	@for x in sketchybar yabai; do \
	  t="$(CURDIR)/$$x"; l="$$HOME/.config/$$x"; \
	  if [ -L "$$l" ] && [ "$$(readlink "$$l")" = "$$t" ]; then echo "ok $$l"; \
	  elif [ -e "$$l" ] || [ -L "$$l" ]; then echo "$$l exists and is not a link to $$t; move it aside first" >&2; exit 1; \
	  else ln -s "$$t" "$$l" && echo "linked $$l -> $$t"; fi; \
	done
	@ln -sfn "$(CURDIR)/spacesd" "$$HOME/.config/kuukan/spacesd" && echo "linked $$HOME/.config/kuukan/spacesd -> $(CURDIR)/spacesd"
	@ln -sfn "$(CURDIR)/config.default.json" "$$HOME/.config/kuukan/config.default.json" && echo "linked $$HOME/.config/kuukan/config.default.json"
	@if [ ! -f "$$HOME/.config/kuukan/config.json" ]; then \
	  cp "$(CURDIR)/config.default.json" "$$HOME/.config/kuukan/config.json" && echo "created $$HOME/.config/kuukan/config.json"; \
	else echo "ok $$HOME/.config/kuukan/config.json (kept existing)"; fi
	@scripts/render-skhdrc.sh -o "$$HOME/.config/kuukan/skhdrc" && echo "rendered $$HOME/.config/kuukan/skhdrc"
	@if [ -L "$$HOME/.config/skhd" ]; then \
	  if [ "$$(readlink "$$HOME/.config/skhd")" = "$(CURDIR)/skhd" ]; then \
	    rm "$$HOME/.config/skhd" && mkdir -p "$$HOME/.config/skhd" && ln -s "$$HOME/.config/kuukan/skhdrc" "$$HOME/.config/skhd/skhdrc" && echo "linked $$HOME/.config/skhd/skhdrc -> $$HOME/.config/kuukan/skhdrc"; \
	  else echo "$$HOME/.config/skhd is a symlink to $$(readlink "$$HOME/.config/skhd"); move it aside first" >&2; exit 1; fi; \
	else \
	  mkdir -p "$$HOME/.config/skhd"; \
	  l="$$HOME/.config/skhd/skhdrc"; t="$$HOME/.config/kuukan/skhdrc"; \
	  if [ -L "$$l" ] && [ "$$(readlink "$$l")" = "$$t" ]; then echo "ok $$l"; \
	  elif [ -e "$$l" ] || [ -L "$$l" ]; then echo "$$l exists and is not a link to $$t; move it aside first" >&2; exit 1; \
	  else ln -s "$$t" "$$l" && echo "linked $$l -> $$t"; fi; \
	fi
	@plist="$$HOME/Library/LaunchAgents/dev.zilly.spacesd.plist"; \
	if [ -L "$$plist" ]; then \
	  echo "ok $$plist (symlink to $$(readlink "$$plist"), kept existing)"; \
	else \
	  sed "s|@SPACESD_BIN@|$(CURDIR)/spacesd/bin/spacesd|g" "$(CURDIR)/spacesd/launchd/dev.zilly.spacesd.plist.in" > "$$plist" && echo "rendered $$plist"; \
	fi
	@spacesd/scripts/setup-codesign.sh
