#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the multicall interface without touching the host's PATH."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


BINARY = str(Path(sys.argv.pop(1) if len(sys.argv) > 1 else "snajpagent").resolve())
HAS_RG = "--without-rg" not in sys.argv
if not HAS_RG:
    sys.argv.remove("--without-rg")


class Toolbox(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="snag tools ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.tools = self.root / "bin"
        self.tools.mkdir()
        self.env = dict(os.environ, PATH=str(self.tools), HOME=str(self.root))
        self.env.pop("RIPGREP_CONFIG_PATH", None)
        self.env.pop("ENV", None)

    def run_tool(self, *args, status=0, data=b""):
        result = subprocess.run([BINARY, *args], input=data, capture_output=True,
                                env=self.env, cwd=self.root, timeout=15)
        self.assertEqual(result.returncode, status, (result.stderr[:512], args))
        return result.stdout

    def shell(self, command, *args, **kwargs):
        return self.run_tool("busybox", "sh", "-c", command, "sh", *args, **kwargs)

    def test_inventory_and_cli(self):
        names = self.run_tool("busybox", "--list").decode().splitlines()
        self.assertEqual(len(names), len(set(names)))
        for name in "sh awk sed grep sort find xargs diff gzip tar unzip vi touch".split():
            self.assertIn(name, names)
        self.assertNotIn("bash", names)
        self.assertEqual("rg" in names, HAS_RG)
        if HAS_RG:
            self.assertIn(b"ripgrep 16.", self.run_tool("rg", "--version"))
            self.assertIn(b"--files-with-matches", self.run_tool("busybox", "rg", "--help"))
        else:
            self.run_tool("rg", "--version", status=127)
            self.run_tool("busybox", "rg", "--version", status=127)
        self.assertIn(b"snajpagent ", self.run_tool("-V"))
        self.run_tool("busybox", "no-such-applet", status=127)

    def test_pipeline_and_nested_lookup(self):
        raw = b"one\ntwo\none\n"
        out = self.shell("cat | sort | uniq -c | awk '{print $1, $2}' | sed 's/one/1/'", data=raw)
        self.assertEqual(out.splitlines(), [b"2 1", b"1 two"])
        out = self.shell("cd bin && sh -c 'env grep two'", data=raw)
        self.assertEqual(out, b"two\n")
        if HAS_RG:
            self.assertEqual(self.shell("cd bin && sh -c 'env rg --version'").splitlines()[0],
                             b"ripgrep 16.0.0")
        self.assertEqual(self.shell("printf abc | gzip | gzip -d"), b"abc")
        self.shell("command-that-does-not-exist", status=127)

    @unittest.skipIf(os.name == "nt", "POSIX executable scripts")
    def test_shadowing_and_path_escape(self):
        for name in ("rg", "grep", "awk", "host-only"):
            path = self.tools / name
            path.write_text("#!/bin/sh\necho HOST\n")
            path.chmod(0o700)
        out = self.shell("printf 'hit\\n' | grep hit | awk '1' | rg hit")
        self.assertEqual(out, b"hit\n" if HAS_RG else b"HOST\n")
        self.assertEqual(self.shell('"$1"; ./bin/rg; host-only', self.tools / "grep"),
                         b"HOST\nHOST\nHOST\n")

    @unittest.skipIf(os.name == "nt" or "WINEPREFIX" in os.environ, "POSIX ENOEXEC")
    def test_executable_text_without_shebang(self):
        text = self.tools / "plain-text-tool"
        text.write_text("printf 'ok\\n' | grep ok\n")
        text.chmod(0o700)
        self.assertEqual(self.shell("plain-text-tool"), b"ok\n")

    def test_file_applets(self):
        self.shell("touch 'two words'; echo content > text; tar czf out.tgz text; "
                   "rm text; tar xzf out.tgz")
        self.assertTrue((self.root / "two words").is_file())
        self.assertEqual((self.root / "text").read_text(), "content\n")
        self.assertEqual(self.shell("find . -name text | xargs grep content"), b"content\n")
        self.assertEqual(self.shell("command -v grep").strip(), b"grep")

    @unittest.skipUnless(HAS_RG, "target without ripgrep")
    def test_upstream_search_and_status(self):
        (self.root / ".git").mkdir()
        (self.root / ".gitignore").write_text("*.ignored\n")
        (self.root / "hidden.ignored").write_text("hit\n")
        (self.root / ".hidden").write_text("hit\n")
        (self.root / "two words.txt").write_text("first\nhit\n")
        self.assertEqual(self.shell("rg --files -0 | xargs -0 rg -n '^hit$'"), b"2:hit\n")
        records = [json.loads(line) for line in self.run_tool("rg", "--json", "hit", ".").splitlines()]
        hits = [record["data"] for record in records if record["type"] == "match"]
        self.assertEqual(len(hits), 1)
        self.assertEqual(hits[0]["line_number"], 2)
        self.assertTrue(hits[0]["path"]["text"].endswith("two words.txt"))
        self.run_tool("rg", "none", ".", status=1)
        self.run_tool("rg", "[", ".", status=2)
        self.shell("rg missing 'two words.txt'", status=1)
        self.shell("rg --nonexistent-flag", status=2)
        config = self.root / "config"
        config.write_text("--ignore-case\n")
        self.env["RIPGREP_CONFIG_PATH"] = str(config)
        self.assertEqual(self.run_tool("rg", "HIT", "two words.txt"), b"hit\n")
        self.run_tool("rg", "--case-sensitive", "HIT", "two words.txt", status=1)

    @unittest.skipUnless(HAS_RG and sys.platform.startswith("linux"), "filesystem supports non-UTF-8 names")
    def test_native_filename_bytes(self):
        name = b"path-\xff"
        with open(os.fsencode(self.root) + b"/" + name, "wb") as handle:
            handle.write(b"ok\n")
        self.assertEqual(self.run_tool("rg", "ok", name), b"ok\n")


if __name__ == "__main__":
    unittest.main()
