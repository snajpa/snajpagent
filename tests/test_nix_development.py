#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the locked native shell entrypoints with the actual Nix evaluator."""
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which("nix"), "Nix is required")
class NixDevelopment(unittest.TestCase):
    def nix(self, *args):
        result = subprocess.run(
            ["nix", "--extra-experimental-features", "nix-command flakes", *args],
            cwd=ROOT, text=True, capture_output=True, timeout=300)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.strip()

    def test_lock_tracks_stable_with_content_identity(self):
        lock = json.loads((ROOT / "flake.lock").read_text())
        node = lock["nodes"][lock["nodes"][lock["root"]]["inputs"]["nixpkgs"]]
        self.assertEqual(node["original"], {
            "owner": "NixOS", "repo": "nixpkgs", "ref": "nixos-26.11", "type": "github"})
        self.assertRegex(node["locked"]["rev"], r"^[0-9a-f]{40}$")
        self.assertRegex(node["locked"]["narHash"], r"^sha256-[A-Za-z0-9+/]{43}=$")

    def test_all_supported_native_shells_evaluate(self):
        shells = json.loads(self.nix("eval", "--json", ".#devShells", "--apply",
                                     "builtins.attrNames"))
        self.assertEqual(shells, ["aarch64-darwin", "aarch64-linux", "x86_64-linux"])
        for system in shells:
            with self.subTest(system=system):
                path = self.nix("eval", "--raw", f".#devShells.{system}.default.drvPath")
                self.assertTrue(path.startswith("/nix/store/") and path.endswith(".drv"), path)

    def test_classic_and_flake_shells_have_identical_inputs(self):
        system = self.nix("eval", "--impure", "--raw", "--expr", "builtins.currentSystem")
        flake = self.nix("eval", "--raw", f".#devShells.{system}.default.drvPath")
        result = subprocess.run(["nix-instantiate", "shell.nix"], cwd=ROOT,
                                text=True, capture_output=True, timeout=300)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), flake)

    def test_shell_exposes_the_patched_native_voice_inputs(self):
        self.assertEqual(os.environ.get("WITH_RESIDENT_VOICE"), "1")
        self.assertTrue(Path(os.environ["RESIDENT_SPEECH_LIB"]).is_file())
        miniaudio = re.search(r"-isystem\s+(\S+)", os.environ["MINIAUDIO_CFLAGS"])
        self.assertIsNotNone(miniaudio)
        header = (Path(miniaudio.group(1)) / "miniaudio.h").read_text()
        self.assertRegex(header, r"#define MA_VERSION_REVISION\s+23\b")
        result = subprocess.run(["pkg-config", "--exists", "snajpagent-vterm", "speexdsp",
                                 "libavformat", "poppler", "yaml-0.1", "libzstd",
                                 "spice-client-glib-2.0 >= 0.39", "libpng"],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_classic_shell_bootstraps_without_host_bash(self):
        with tempfile.TemporaryDirectory() as directory:
            bash = Path(directory) / "bash"
            bash.write_text("#!" + shutil.which("sh") + "\nexit 97\n")
            bash.chmod(0o755)
            environment = dict(os.environ, NIX_PATH="",
                               PATH=directory + os.pathsep + os.environ["PATH"])
            environment.pop("NIX_BUILD_SHELL", None)
            result = subprocess.run(
                [shutil.which("nix-shell"), "--pure", "--run",
                 'test "${BASH_VERSINFO[0]}" -ge 5 && test "$WITH_RESIDENT_VOICE" = 1'],
                cwd=ROOT, env=environment, capture_output=True, text=True, timeout=300)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_shell_provides_native_process_inspection(self):
        program = shutil.which("ps")
        self.assertIsNotNone(program)
        self.assertTrue(program.startswith("/nix/store/"), program)
        result = subprocess.run([program, "-axo", "pid=,ppid=,lstart=,command="],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(str(os.getpid()), [row.split()[0] for row in result.stdout.splitlines()
                                       if row.split()])

    def test_audio_flags_link_the_native_transport(self):
        code = (
            "#include <miniaudio.h>\n#include <rtc/rtc.h>\n#include <opus/opus.h>\n"
            "#include <speex/speex_echo.h>\n"
            "int main(void) { return rtcIsOpen(-1) || opus_get_version_string()==0 || "
            "speex_echo_state_init(480,6000)==0; }\n")
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "audio.c"
            source.write_text(code)
            command = shlex.split(os.environ.get("CC", "cc"))
            command += ["-O0", "-Wall", "-Wextra", "-Werror"]
            for name in ("MINIAUDIO_CFLAGS", "RTC_CFLAGS", "AEC_CFLAGS"):
                command.extend(shlex.split(os.environ[name]))
            command += [str(source), "-o", str(Path(directory) / "audio")]
            for name in ("RTC_LIBS", "AEC_LIBS"):
                command.extend(shlex.split(os.environ[name]))
            result = subprocess.run(command, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
