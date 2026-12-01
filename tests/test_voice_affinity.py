#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Native call creation must retain the real owner's stable session affinity."""

import configparser
import fcntl
import http.server
import json
import os
from pathlib import Path
import pty
import select
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import unittest

import store_history
import tmux_terminal as harness

BINARY = Path(sys.argv.pop(1)).resolve()
store_history.READER = Path(sys.argv.pop(1)).resolve()


class NativeAffinityTests(unittest.TestCase):
    def setUp(self):
        # Real owner sockets must fit macOS's Unix socket path limit.
        self.tmp = tempfile.TemporaryDirectory(prefix="sva-", dir="/tmp")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()
        self.native_requests = []
        self.working_headers = []
        self.working = harness.FakeResponses(credential="working-fixture-key")
        self.addCleanup(self.working.close)

        def reply(handler, request, sequence):
            self.working_headers.append(dict(handler.headers))
            self.working.reply(handler, self.working.response_body(
                sequence, "Synthetic fixture ready.").encode(), close_header=True)

        self.working.runtime_handler = reply
        owner = self

        class Native(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                owner.native_requests.append({"path": self.path, "headers": dict(self.headers),
                                              "body": json.loads(body)})
                # One temporary rejection exercises the actual owner's renewal;
                # final rejections stop before a media connection or device opens.
                transient = len(owner.native_requests) == 1
                error = {"error": {"type": "server_error" if transient else "invalid_request_error",
                                   "code": "server_error" if transient else "fixture_finished",
                                   "message": "Synthetic native creation response"}}
                harness.FakeResponses.reply(self, json.dumps(error).encode(), "application/json",
                                            503 if transient else 400, close_header=True)

            def log_message(self, *_args):
                pass

        self.native = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Native)
        self.native.daemon_threads = True
        self.native_thread = threading.Thread(target=self.native.serve_forever)
        self.native_thread.start()
        self.addCleanup(self.close_native)
        config = configparser.ConfigParser(interpolation=None)
        config["agent"] = {"model": "host-model", "read_agents_md": "false"}
        config["provider working"] = {
            "base_url": f"http://127.0.0.1:{self.working.port}/v1",
            "api_key": "${SNAG_TEST_WORKING_KEY}", "exact_token_count": "false",
            "native_compaction": "false", "auto_compact_input_tokens": "0",
        }
        config["provider native"] = {
            "base_url": f"http://127.0.0.1:{self.native.server_port}/backend-api/codex",
            "api_key": "${SNAG_TEST_NATIVE_KEY}", "connect_timeout_ms": "2000",
            "request_timeout_ms": "3000", "idle_timeout_ms": "2000",
        }
        config["audio"] = {"provider": "native", "realtime_model": "gpt-live-1-codex"}
        config["ui"] = {"typing_pause_ms": "50", "color": "never"}
        self.config = self.root / "config.ini"
        with self.config.open("w") as stream:
            config.write(stream)

    def close_native(self):
        self.native.shutdown()
        self.native.server_close()
        self.native_thread.join(timeout=3)
        self.assertFalse(self.native_thread.is_alive())

    def run_owner(self, name, manual_restart):
        root = self.root / name
        root.mkdir(mode=0o700)
        state = root / "state"
        state.mkdir(mode=0o700)
        pcm = root / "input.pcm"
        pcm.write_bytes(bytes(48000))
        rendered = root / "rendered.pcm"
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
        env = os.environ | {
            "HOME": str(root), "TERM": "xterm-256color", "SNAG_VOICE_EVAL_OWNER": "allow-live",
            "SNAG_VOICE_EVAL_INPUT": str(pcm), "SNAG_VOICE_EVAL_OUTPUT": str(rendered),
            "SNAG_VOICE_EVAL_UPLINK": str(root / "uplink.pcm"),
            "SNAG_TEST_WORKING_KEY": "working-fixture-key", "SNAG_TEST_NATIVE_KEY": "native-fixture-key",
        }
        for key in ("SNAJPAGENT_DOTDIR", "SNAJPAGENT_TEST_OPENAI_BASE"):
            env.pop(key, None)
        child = subprocess.Popen([
            str(BINARY), "--config", str(self.config), "--dotdir", str(state),
            "--provider", "working", "--debug", "--no-listen", "--no-client",
            "Initialize this synthetic fixture session.",
        ], cwd=root, env=env, stdin=slave, stdout=slave, stderr=slave)
        children = harness.FixtureChildren(child.pid)
        os.close(slave)
        output = bytearray()

        def pump():
            children.remember()
            ready, _, _ = select.select([master], [], [], .05)
            if ready:
                try:
                    output.extend(os.read(master, 65536))
                except OSError:
                    pass

        def records():
            paths = store_history.journal_paths(state)
            return store_history.read_events(paths[0]) if paths else []

        def wait(predicate):
            end = time.monotonic() + 12
            while child.poll() is None and time.monotonic() < end:
                if predicate():
                    return
                pump()
                if b"Native voice is unavailable in this audio-disabled build" in output:
                    self.skipTest("native RTC is unavailable in this audio-disabled build")
            self.fail(output.decode(errors="replace")[-4000:])

        def stopped(count):
            return sum(row["type"] == "voice_event" and
                       row["data"]["event"].get("type") == "voice_stopped"
                       for row in records()) >= count

        try:
            wait(lambda: any(row["type"] == "turn_completed" for row in records()))
            os.write(master, b"/voice on\r")
            wait(lambda: stopped(1))
            if manual_restart:
                os.write(master, b"/voice on\r")
                wait(lambda: stopped(2))
            os.write(master, b"/exit\r")
            end = time.monotonic() + 5
            while child.poll() is None and time.monotonic() < end:
                pump()
            self.assertEqual(child.poll(), 0, output.decode(errors="replace")[-2000:])
            self.assertFalse(rendered.exists(), "a rejected call must not open even a fixture device")
            journal, = store_history.journal_paths(state)
            return journal.parent.name
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=3)
            children.close()
            os.close(master)

    def test_creation_renewal_and_new_voice_use_the_owning_session(self):
        first = self.run_owner("first", True)
        second = self.run_owner("second", False)
        self.assertNotEqual(first, second)
        self.assertEqual(len(self.working_headers), 2)
        self.assertEqual(len(self.native_requests), 4)
        for headers, identity in zip(self.working_headers, (first, second)):
            self.assertEqual({k.lower(): v for k, v in headers.items()}["session_id"], identity)
        for request, identity in zip(self.native_requests, (first, first, first, second)):
            self.assertEqual(request["path"],
                             "/backend-api/codex/realtime/calls?intent=quicksilver&architecture=avas")
            headers = {k.lower(): v for k, v in request["headers"].items()}
            self.assertEqual(headers.get("session_id"), identity)
            self.assertEqual(headers["authorization"], "Bearer native-fixture-key")
            self.assertIn("sdp", request["body"])
            self.assertIn("initial_items", request["body"]["session"])


if __name__ == "__main__":
    unittest.main()
