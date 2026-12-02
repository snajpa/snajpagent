#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the installed notice collector with temporary Cargo metadata."""

import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("notices", ROOT / "tools/native_voice_notices.py")
notices = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(notices)


class NoticesTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.supplements = self.root / "supplements"
        self.supplements.mkdir()
        (self.supplements / "sources.json").write_text("[]")
        self.patch = mock.patch.object(notices, "SUPPLEMENTS", self.supplements)
        self.patch.start()
        self.addCleanup(self.patch.stop)
        self.crate = self.root / "crate"
        self.crate.mkdir()
        (self.crate / "Cargo.toml").touch()
        self.package = {"id": "crate", "name": "fixture", "version": "1.0.0",
                        "manifest_path": str(self.crate / "Cargo.toml"), "license": "MIT"}
        self.graph = {"resolve": {"root": "crate", "nodes": [{"id": "crate"}]},
                      "packages": [self.package]}
        self.metadata = self.root / "metadata.json"
        self.output = self.root / "output"

    def collect(self):
        self.metadata.write_text(json.dumps(self.graph))
        notices.collect(self.metadata, self.output)

    def test_selected_package_text_is_exact(self):
        (self.crate / "LICENSE-MIT").write_bytes(b"license\n")
        self.graph["packages"].append({"id": "other", "name": "unselected", "version": "2"})
        self.collect()
        record = json.loads((self.output / "index.json").read_text())
        self.assertEqual(len(record), 1)
        self.assertEqual(record[0]["package"], "fixture-1.0.0")
        self.assertEqual((self.output / "fixture-1.0.0/LICENSE-MIT").read_bytes(), b"license\n")
        with self.assertRaises(FileExistsError):
            self.collect()

    def test_missing_text_leaves_no_completion_index(self):
        with self.assertRaisesRegex(ValueError, "missing license"):
            self.collect()
        self.assertFalse((self.output / "index.json").exists())

    def test_license_cannot_escape_package(self):
        (self.root / "outside").write_text("not a package license")
        (self.crate / "LICENSE").symlink_to(self.root / "outside")
        with self.assertRaisesRegex(ValueError, "escapes package"):
            self.collect()
        self.assertFalse((self.output / "index.json").exists())

    def test_pinned_supplement(self):
        data = b"upstream MIT text\n"
        path = self.supplements / "fixture-1.0.0.txt"
        path.write_bytes(data)
        (self.supplements / "sources.json").write_text(json.dumps([
            {"package": "fixture-1.0.0", "sha256": hashlib.sha256(data).hexdigest()}]))
        self.collect()
        self.assertEqual((self.output / "fixture-1.0.0/fixture-1.0.0.txt").read_bytes(), data)
        path.write_bytes(b"changed")
        self.output = self.root / "changed-output"
        with self.assertRaisesRegex(ValueError, "digest differs"):
            self.collect()

    def test_missing_resolved_package_is_rejected(self):
        self.graph["resolve"]["nodes"].append({"id": "absent"})
        with self.assertRaisesRegex(ValueError, "incomplete resolved"):
            self.collect()
        self.assertFalse(self.output.exists())

    def test_project_license_requires_project_source(self):
        self.package["name"] = "snajpagent-speech"
        self.package["license"] = "GPL-2.0-only"
        with self.assertRaisesRegex(ValueError, "source binding"):
            self.collect()


if __name__ == "__main__":
    unittest.main()
