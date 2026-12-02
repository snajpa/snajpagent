#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest import mock


SPEC = importlib.util.spec_from_file_location(
    "native_voice_sources", Path(__file__).resolve().parents[1] / "tools/native_voice_sources.py")
sources = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(sources)


class SourcePreparationTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.addCleanup(self.temporary.cleanup)

    def archive(self, entries, name="source.tar"):
        path = self.root / name
        with tarfile.open(path, "w") as archive:
            for name, kind, value in entries:
                member = tarfile.TarInfo(name)
                member.type = kind
                if kind == tarfile.REGTYPE:
                    member.size = len(value)
                    archive.addfile(member, io.BytesIO(value))
                else:
                    member.linkname = value
                    archive.addfile(member)
        return path, {"prefix": "source", "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}

    def test_digest_checked_before_any_unpack(self):
        archive, spec = self.archive([("source/a", tarfile.REGTYPE, b"a")])
        spec["sha256"] = "0" * 64
        destination = self.root / "out"
        with self.assertRaises(ValueError):
            sources.unpack(archive, destination, spec)
        self.assertFalse(destination.exists())

    def test_internal_license_links_are_regular_files(self):
        archive, spec = self.archive([
            ("source/LICENSE", tarfile.REGTYPE, b"license text"),
            ("source/crate/LICENSE", tarfile.SYMTYPE, "../LICENSE"),
        ])
        destination = self.root / "out"
        sources.unpack(archive, destination, spec)
        self.assertEqual((destination / "crate/LICENSE").read_bytes(), b"license text")
        self.assertFalse((destination / "crate/LICENSE").is_symlink())

    def test_unsafe_or_ambiguous_entries_are_rejected(self):
        cases = [
            [("/source/a", tarfile.REGTYPE, b"a")],
            [("source/../a", tarfile.REGTYPE, b"a")],
            [("other/a", tarfile.REGTYPE, b"a")],
            [("source/a", tarfile.SYMTYPE, "../../outside")],
            [("source/a", tarfile.LNKTYPE, "source/b")],
            [("source/a", tarfile.FIFOTYPE, "")],
            [("source/a", tarfile.REGTYPE, b"a"), ("source/a", tarfile.REGTYPE, b"b")],
        ]
        for index, entries in enumerate(cases):
            archive, spec = self.archive(entries, str(index) + ".tar")
            destination = self.root / str(index)
            with self.subTest(entries=entries), self.assertRaises(ValueError):
                sources.unpack(archive, destination, spec)
            self.assertFalse(destination.exists())

    def test_prepared_manifest_cannot_be_silently_replaced(self):
        destination = self.root / "prepared"
        destination.mkdir()
        manifests = {
            "ptts/Cargo.toml": 'xn = "0.2.11"\nsafetensors = "0.7.0"\n',
            "xn/Cargo.toml": '[dependencies.safetensors]\nversion = "0.7"\n',
        }
        for name, text in manifests.items():
            path = destination / name
            path.parent.mkdir()
            path.write_text(text)
        sources.patch_manifests(destination)
        for name in manifests:
            text = (destination / name).read_text()
            self.assertIn('package = "snajpagent-tensor-file"', text)
            self.assertNotIn(str(sources.ROOT), text)
        recipe = {"sources": sources.SOURCES, "script_sha256": sources.digest(Path(sources.__file__))}
        stamp = {"recipe": recipe, "manifests": {
            name: sources.digest(destination / name) for name in manifests}}
        (destination / "prepared.json").write_text(json.dumps(stamp))
        with mock.patch.object(sources, "DESTINATION", destination):
            sources.prepare({})
            (destination / "xn/Cargo.toml").write_text("changed")
            with self.assertRaises(ValueError):
                sources.prepare({})
            self.assertEqual((destination / "xn/Cargo.toml").read_text(), "changed")


if __name__ == "__main__":
    unittest.main()
