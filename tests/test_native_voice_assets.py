#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Integrity, ownership and failure tests for the real voice asset preparer."""

import hashlib
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("voice_assets", ROOT / "tools/native_voice_assets.py")
assets = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(assets)


class AssetsTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.source = self.root / "source"
        self.source.mkdir()
        self.destination = self.root / "bundle"
        self.payloads = {"speech/alba.safetensors": b"model-matched voice cache",
                         "ggml-small.bin": b"recognition model",
                         "speech/config.json": b'{"architecture":"fixture"}\n'}
        self.document = {"format": 1, "speech_base": "https://example.invalid/revision/english",
                         "files": []}
        sources = [{"speech_path": "embeddings/alba.safetensors"},
                   {"url": "https://example.invalid/recognition"}, {"local": "config.json"}]
        for (name, data), origin in zip(self.payloads.items(), sources):
            self.document["files"].append({"name": name, "bytes": len(data),
                "sha256": hashlib.sha256(data).hexdigest(), **origin})
            path = self.source / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        (self.root / "config.json").write_bytes(self.payloads["speech/config.json"])
        self.manifest = self.root / "recipe.json"
        self.save_recipe()
        self.patch_root = patch.object(assets, "ROOT", self.root)
        self.patch_manifest = patch.object(assets, "MANIFEST", self.manifest)
        self.patch_root.start()
        self.patch_manifest.start()
        self.addCleanup(self.temp.cleanup)
        self.addCleanup(self.patch_root.stop)
        self.addCleanup(self.patch_manifest.stop)

    def save_recipe(self):
        self.manifest.write_text(json.dumps(self.document))

    def test_local_copy_and_read_only_verification(self):
        with patch.object(assets.urllib.request, "urlopen", side_effect=AssertionError("network")):
            self.assertTrue(assets.prepare(self.destination, self.source))
            before = {p: p.stat().st_mtime_ns for p in self.destination.rglob("*") if p.is_file()}
            self.assertFalse(assets.prepare(self.destination))
            self.assertEqual(before, {p: p.stat().st_mtime_ns for p in before})
        for name, data in self.payloads.items():
            self.assertEqual((self.destination / name).read_bytes(), data)
            self.assertEqual((self.source / name).read_bytes(), data)
            self.assertFalse((self.destination / name).samefile(self.source / name))
        self.assertEqual((self.destination / "manifest.json").read_bytes(), self.manifest.read_bytes())

    def test_network_uses_one_speech_revision(self):
        def download(url, timeout):
            self.assertEqual(timeout, 120)
            expected = {self.document["speech_base"] + "/embeddings/alba.safetensors":
                        self.payloads["speech/alba.safetensors"],
                        "https://example.invalid/recognition": self.payloads["ggml-small.bin"]}
            return io.BytesIO(expected[url])
        with patch.object(assets.urllib.request, "urlopen", side_effect=download) as request:
            self.assertTrue(assets.prepare(self.destination))
            self.assertEqual(request.call_count, 2)

    def test_mismatched_cached_preset_is_not_replaced_or_published(self):
        path = self.source / "speech/alba.safetensors"
        bad = b"x" * len(self.payloads["speech/alba.safetensors"])
        path.write_bytes(bad)
        with patch.object(assets.urllib.request, "urlopen", side_effect=AssertionError("network")):
            with self.assertRaisesRegex(ValueError, "digest differs"):
                assets.prepare(self.destination, self.source)
        self.assertEqual(path.read_bytes(), bad)
        self.assertFalse((self.destination / "speech/alba.safetensors").exists())
        self.assertFalse((self.destination / "manifest.json").exists())
        self.assertEqual((self.destination / "speech/.alba.safetensors.part").read_bytes(), bad)

    def test_truncated_and_oversized_downloads_leave_no_complete_bundle(self):
        for data in (b"short", b"x" * 100):
            with self.subTest(length=len(data)):
                destination = self.root / ("bad-" + str(len(data)))
                with patch.object(assets.urllib.request, "urlopen", return_value=io.BytesIO(data)):
                    with self.assertRaises(ValueError):
                        assets.prepare(destination)
                self.assertFalse((destination / "manifest.json").exists())
                self.assertFalse((destination / "speech/alba.safetensors").exists())

    def test_existing_unowned_and_incomplete_directories_are_unchanged(self):
        self.destination.mkdir()
        sentinel = self.destination / "keep"
        sentinel.write_bytes(b"operator data")
        with self.assertRaisesRegex(ValueError, "destination already exists"):
            assets.prepare(self.destination, self.source)
        self.assertEqual(list(self.destination.iterdir()), [sentinel])
        self.assertEqual(sentinel.read_bytes(), b"operator data")

    def test_modified_completed_bundle_is_rejected_without_fetching(self):
        assets.prepare(self.destination, self.source)
        path = self.destination / "speech/alba.safetensors"
        path.write_bytes(b"x" * path.stat().st_size)
        with patch.object(assets.urllib.request, "urlopen", side_effect=AssertionError("network")):
            with self.assertRaisesRegex(ValueError, "digest differs"):
                assets.prepare(self.destination)
        self.assertEqual(path.read_bytes(), b"x" * path.stat().st_size)

    def test_symlink_destination_is_not_followed(self):
        self.destination.symlink_to(self.source, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "destination already exists"):
            assets.prepare(self.destination)
        self.assertFalse((self.source / "manifest.json").exists())

    def test_completed_bundle_refuses_extra_files_and_symlinked_directories(self):
        assets.prepare(self.destination, self.source)
        extra = self.destination / "unrelated.txt"
        extra.write_bytes(b"operator data")
        with self.assertRaisesRegex(ValueError, "unexpected file"):
            assets.prepare(self.destination)
        self.assertEqual(extra.read_bytes(), b"operator data")
        extra.unlink()
        speech = self.destination / "speech"
        moved = self.root / "moved-speech"
        speech.rename(moved)
        speech.symlink_to(moved, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "symlink"):
            assets.prepare(self.destination)
        self.assertEqual((moved / "alba.safetensors").read_bytes(),
                         self.payloads["speech/alba.safetensors"])

    def test_publication_refuses_a_concurrent_destination(self):
        original = assets.os.link
        def competing_writer(source, target):
            target.write_bytes(b"concurrent writer")
            original(source, target)
        with patch.object(assets.os, "link", side_effect=competing_writer):
            with self.assertRaises(FileExistsError):
                assets.prepare(self.destination, self.source)
        self.assertEqual((self.destination / "speech/alba.safetensors").read_bytes(), b"concurrent writer")
        self.assertFalse((self.destination / "manifest.json").exists())

    def test_invalid_recipe_does_not_create_destination(self):
        for name in ("../escape", "/absolute", "manifest.json", "speech\\escape"):
            with self.subTest(name=name):
                self.document["files"][0]["name"] = name
                self.save_recipe()
                with self.assertRaises(ValueError):
                    assets.prepare(self.destination, self.source)
                self.assertFalse(self.destination.exists())


class PublishedRecipeTest(unittest.TestCase):
    def test_speech_files_share_the_model_checkpoint_directory(self):
        _, document = assets.recipe()
        by_name = {item["name"]: item for item in document["files"]}
        self.assertEqual(by_name["speech/model.safetensors"]["speech_path"], "model.safetensors")
        self.assertEqual(by_name["speech/tokenizer.json"]["speech_path"], "tokenizer.json")
        self.assertEqual(by_name["speech/alba.safetensors"]["speech_path"], "embeddings/alba.safetensors")
        self.assertTrue(document["speech_base"].endswith("/languages/english_2026-10"))
        # The legacy English cache fits the tensor dimensions but belongs to a
        # different checkpoint. Keep this release's published cache binding.
        self.assertEqual(by_name["speech/alba.safetensors"]["sha256"],
                         "5850f417028fb2bf6de31e5e395e56ee7a21ac0e52ef31aebd4a6a2847d72e9c")
        for item in document["files"]:
            if "local" in item:
                assets.verified(ROOT / item["local"], item)


if __name__ == "__main__":
    unittest.main()
