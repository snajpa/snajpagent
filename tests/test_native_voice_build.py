#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the resident dependency's real Nix source selection."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
DEFINITION = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else (
    ROOT / "nix/resident-speech.nix")
INPUTS = ("COPYING", "native/toolbox", "native/speech", "native/speech-tokenizer", "native/tensor-file",
          "tools/native_voice_sources.py", "tools/native_voice_notices.py")


class SpeechBuildInputs(unittest.TestCase):
    def test_local_and_git_store_inputs_bind_only_dependency_sources(self):
        with tempfile.TemporaryDirectory(prefix="snajpagent-nix-inputs.") as temporary:
            root = Path(temporary)
            shutil.copytree(ROOT / "nix", root / "nix")
            shutil.copy2(DEFINITION, root / "nix/resident-speech.nix")
            original = root / "original"
            original.mkdir()
            for name in INPUTS:
                source, target = ROOT / name, original / name
                target.parent.mkdir(parents=True, exist_ok=True)
                if source.is_dir():
                    shutil.copytree(source, target)
                else:
                    shutil.copy2(source, target)
            (original / "README.md").write_text("unrelated application prose\n")
            unrelated = root / "unrelated"
            shutil.copytree(original, unrelated)
            (unrelated / "README.md").write_text("changed unrelated application prose\n")
            changed = root / "changed"
            shutil.copytree(original, changed)
            with (changed / "native/speech/src/lib.rs").open("a") as output:
                output.write("\n// Changed source-input fixture.\n")
            expression = root / "check.nix"
            expression.write_text('''
let
  pkgs = (import ./nix/portable.nix { buildVersion = "0.99.9-fixture"; }).pkgs;
  speech = source: import ./nix/resident-speech.nix {
    inherit pkgs source;
    target = "x86_64-unknown-linux-musl";
  };
  store = path: builtins.path { inherit path; name = "source"; };
  local = (speech ./original).src;
  fetched = (speech (store ./original)).src;
  ignored = (speech (store ./unrelated)).src;
  changed = (speech (store ./changed)).src;
in {
  local_matches_store = toString local == toString fetched;
  unrelated_preserves_input = toString fetched == toString ignored;
  body_changes_input = toString fetched != toString changed;
  selected = toString fetched;
}
''')
            result = subprocess.run(["nix-instantiate", "--eval", "--strict", "--json",
                                     "--read-write-mode", str(expression)], text=True,
                                    capture_output=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(result.stdout)
            for claim in ("local_matches_store", "unrelated_preserves_input", "body_changes_input"):
                self.assertIs(report[claim], True, report)
            selected = Path(report["selected"])
            self.assertFalse((selected / "README.md").exists())
            toolbox = selected / "native/toolbox"
            for name in ("Cargo.toml", "Cargo.lock", "lib.rs", "ripgrep.patch", "sources.json"):
                self.assertTrue((toolbox / name).is_file(), name)
            self.assertFalse((toolbox / "busybox.py").exists())
            for name in INPUTS:
                self.assertTrue((selected / name).exists(), name)


if __name__ == "__main__":
    unittest.main()
