"""scripts/check against scratch repos: core checker behavior and kuukan's repo rules."""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

CHECK = Path(__file__).resolve().parent.parent / "check"
REPO = CHECK.parent.parent
REPO_CHECKS = REPO / "checks.toml"

CONFIG = """
[allow]
timers = ["src/time.ts"]

[[rule]]
id = "timers"
pattern = '\\bsetTimeout\\s*\\('
include = ["src/**"]
message = "Use src/time.ts."
"""


class CheckTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        subprocess.run(["git", "init", "-q", str(self.root)], check=True)
        (self.root / "src").mkdir()
        (self.root / "checks.toml").write_text(CONFIG)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def write(self, name: str, text: str) -> None:
        (self.root / name).parent.mkdir(parents=True, exist_ok=True)
        (self.root / name).write_text(text)

    def use_repo_rule(self, rule_id: str) -> None:
        config = tomllib.loads(REPO_CHECKS.read_text())
        rule = next(r for r in config["rule"] if r["id"] == rule_id)
        allow = config.get("allow", {})
        lines = [f"[allow]\n{json.dumps(rule_id)} = {json.dumps(allow[rule_id])}"] if rule_id in allow else []
        lines += ["[[rule]]"] + [f"{k} = {json.dumps(v)}" for k, v in rule.items()]
        self.write("checks.toml", "\n".join(lines) + "\n")

    def run_check(self, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, "-B", str(CHECK), str(self.root), *args], capture_output=True, text=True, check=False
        )

    def test_hit_fails_with_rule_message(self) -> None:
        self.write("src/a.ts", "setTimeout(f, 1);\n")
        out = self.run_check()
        self.assertEqual(out.returncode, 1)
        self.assertIn("src/a.ts:1", out.stdout)
        self.assertIn("Fix: Use src/time.ts.", out.stdout)

    def test_comments_and_allowed_files_pass(self) -> None:
        self.write("src/a.ts", "// setTimeout(f, 1)\n/* setTimeout(f, 1) */\nconst s = 'setTimeout';\n")
        self.write("src/time.ts", "setTimeout(f, 1);\n")
        self.assertEqual(self.run_check().returncode, 0)

    def test_baseline_ratchet_only_lowers(self) -> None:
        self.write("src/a.ts", "setTimeout(f, 1);\nsetTimeout(g, 1);\n")
        self.write(".checks-baseline.json", json.dumps({"timers": {"src/a.ts": 2}}))
        self.assertEqual(self.run_check().returncode, 0)

        self.write("src/a.ts", "setTimeout(f, 1);\n")
        self.assertIn("--update", self.run_check().stdout)
        self.assertEqual(self.run_check("--update").returncode, 0)
        self.assertEqual(json.loads((self.root / ".checks-baseline.json").read_text()), {"timers": {"src/a.ts": 1}})

        self.write("src/b.ts", "setTimeout(f, 1);\n")
        self.assertEqual(self.run_check("--update").returncode, 1)

    def test_update_refuses_moved_hit(self) -> None:
        self.write("src/a.ts", "setTimeout(f, 1);\n")
        self.write("src/b.ts", "setTimeout(f, 1);\n")
        self.write(".checks-baseline.json", json.dumps({"timers": {"src/a.ts": 2}}))
        out = self.run_check("--update")
        self.assertEqual(out.returncode, 1, out.stdout)
        self.assertIn("timers (src/b.ts)", out.stdout)

    def test_packs_are_refused(self) -> None:
        self.write("checks.toml", 'packs = ["swift"]\n' + CONFIG)
        out = self.run_check()
        self.assertEqual(out.returncode, 2)
        self.assertIn("packs are gone", out.stderr)

    def test_kuukan_proof_sleeps_and_pipefail_grep_q(self) -> None:
        self.use_repo_rule("proof-sleeps")
        self.write("scripts/proofs/a.sh", "# sleep 1\nsleep 2\n")
        out = self.run_check()
        self.assertEqual(out.returncode, 1)
        self.assertIn("scripts/proofs/a.sh:2", out.stdout)

        self.use_repo_rule("pipefail-grep-q")
        self.write("scripts/proofs/a.sh", 'foo | grep -q bar\n')
        out = self.run_check()
        self.assertEqual(out.returncode, 1)
        self.assertIn("scripts/proofs/a.sh:1", out.stdout)
        self.write("scripts/proofs/a.sh", 'out="$(foo)"\ngrep -q bar <<<"$out"\n')
        self.assertEqual(self.run_check().returncode, 0)

    def test_kuukan_script_roots(self) -> None:
        good = 'cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.."\n'
        self.use_repo_rule("proof-checkout-from-cwd")
        self.write("scripts/proofs/a.sh", '# git rev-parse --show-toplevel\ncd "$(git rev-parse --show-toplevel)"\n')
        out = self.run_check()
        self.assertEqual(out.returncode, 1)
        self.assertIn("scripts/proofs/a.sh:2", out.stdout)
        self.write("scripts/proofs/a.sh", good + 'top="$(git -C "$dir" rev-parse --show-toplevel)"\n')
        self.assertEqual(self.run_check().returncode, 0)

        self.use_repo_rule("cdpath-script-dir")
        for bad in ('ROOT="$(cd "$(dirname "$0")/../.." && pwd -P)"\n', 'cd "$(dirname "${BASH_SOURCE[0]}")/.."\n'):
            for name in ("scripts/a.sh", "scripts/tests/a.sh"):
                with self.subTest(name=name, bad=bad):
                    self.write(name, bad)
                    out = self.run_check()
                    self.assertEqual(out.returncode, 1)
                    self.assertIn(f"{name}:1", out.stdout)
                    self.write(name, good)
                    self.assertEqual(self.run_check().returncode, 0)

    def test_kuukan_spacesd_and_bar_invariants(self) -> None:
        self.use_repo_rule("c-no-cfrunlooprun")
        self.write("spacesd/src/main.c", "// CFRunLoopRun() is wrong\nCFRunLoopRun();\n")
        out = self.run_check()
        self.assertEqual(out.returncode, 1)
        self.assertIn("spacesd/src/main.c:2", out.stdout)

        self.use_repo_rule("c-no-yabai-destroy")
        self.write("spacesd/src/actions.c", 'yabai_cmdf("space --destroy %d", idx);\n')
        self.assertEqual(self.run_check().returncode, 1)

        self.use_repo_rule("c-no-yabai-window-focus")
        self.write("spacesd/src/actions.c", 'yabai_cmdf("window --focus %u", wid);\n')
        self.assertEqual(self.run_check().returncode, 1)

        self.use_repo_rule("bar-no-space-policy")
        self.write("sketchybar/plugins/foo.sh", "yabai -m space --focus 2\n")
        self.assertEqual(self.run_check().returncode, 1)
        self.write("sketchybar/plugins/foo.sh", "# yabai -m space --focus 2\n")
        self.assertEqual(self.run_check().returncode, 0)

        self.use_repo_rule("bar-no-osascript")
        self.write("sketchybar/plugins/foo.sh", "osascript -e 'get volume settings'\n")
        self.assertEqual(self.run_check().returncode, 1)
        self.write("sketchybar/plugins/foo.sh", "# osascript is forbidden\n")
        self.assertEqual(self.run_check().returncode, 0)

        self.use_repo_rule("bar-no-appkit-helper")
        self.write("sketchybar/plugins/foo.swift", "import AppKit\n")
        self.assertEqual(self.run_check().returncode, 1)
        self.write("sketchybar/plugins/foo.swift", "import Foundation\n")
        self.assertEqual(self.run_check().returncode, 0)

        self.use_repo_rule("bar-no-bluetooth-status-event")
        self.write("sketchybar/sketchybarrc", '--add event bt "com.apple.bluetooth.status"\n')
        self.assertEqual(self.run_check().returncode, 1)
        self.write("sketchybar/sketchybarrc", "--add event theme_change AppleInterfaceThemeChangedNotification\n")
        self.assertEqual(self.run_check().returncode, 0)


if __name__ == "__main__":
    unittest.main()
