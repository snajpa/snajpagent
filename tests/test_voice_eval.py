#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Offline regressions for opt-in voice evaluation and its evidence assertions."""

import copy
import importlib.util
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("voice_eval", ROOT / "tools/voice_eval.py")
EVAL = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(EVAL)


def event(kind, ms, **data):
    return {"kind": kind, "ms": ms, "data": data}


def turn(ms, role, text, identity="reply"):
    return event("provider", ms, type="turn.done",
                 turn={"id": identity, "role": role, "transcript": text})


def start(ms, identity="reply"):
    return event("provider", ms, type="turn.created",
                 turn={"id": identity, "role": "assistant"})


def good_case(name):
    events = [
        event("configuration", 0, case=name, model="test", voice="test", version="fixture"),
        event("media_ready", 1), event("context_sent", 1001),
    ]
    final = {"captured_frames": 800000, "decoded_active": 0, "played_active": 0,
             "decoded_while_listening": 0, "result_sent": False}
    if name != "silence":
        events.append(event("input_started", 2501))
        events.append(turn(4000, "user", "What are we doing in this session?", "question"))
        final.update(decoded_active=100, played_active=100)
    if name == "recall":
        events.extend([start(5000),
                       event("provider", 5100, type="output_transcript.added", item={"text": "Green"}),
                       turn(6000, "assistant", "The dial is green. We are checking its battery.")])
    if name in ("delegation", "barge"):
        if name == "barge":
            events.extend([start(4300, "first"),
                           event("provider", 4400, type="output_transcript.added",
                                 item={"text": "A pendulum"}),
                           event("near_started", 5000),
                           event("notice", 5100, type="voice_interrupted"),
                           turn(5200, "assistant", "A pendulum swings.", "first"),
                           event("media", 5201, user_speaking=True, played_active=100),
                           event("media", 5401, user_speaking=True, played_active=100)])
            final["decoded_while_listening"] = 300
        else:
            events = [entry for entry in events if entry["kind"] != "provider"]
        events.extend([
            turn(6000, "user", "Please inspect the files and report the battery type.", "request"),
            event("notice", 7000, type="voice_handoff", request="Inspect the battery type"),
            event("queue_ack_sent", 7000),
            event("result_sent", 10000, text="One AA battery"), start(10500),
            event("provider", 10600, type="output_transcript.added", item={"text": "One AA battery"}),
            turn(12000, "assistant", "The project uses one AA battery."),
        ])
        final["result_sent"] = True
    events.append(event("finished", 35000, **final))
    return sorted(events, key=lambda entry: entry["ms"])


class Assertions(unittest.TestCase):
    def check_failure(self, name, events, phrase):
        result = EVAL.assess(name, events, 0)
        self.assertFalse(result["passed"], result)
        self.assertTrue(any(phrase in message for message in result["failures"]), result)

    def test_complete_scenarios(self):
        for name in EVAL.CASES:
            with self.subTest(name=name):
                result = EVAL.assess(name, good_case(name), 0)
                self.assertTrue(result["passed"], result)

    def test_incomplete_and_failed_driver(self):
        self.check_failure("silence", [], "complete bounded run")
        self.assertFalse(EVAL.assess("silence", good_case("silence"), 1)["passed"])
        events = good_case("silence") + [event("failure", 36000)]
        self.check_failure("silence", events, "driver failure")

    def test_zero_pcm_transcript_and_unfinished_output_fail(self):
        for kind in ("input_transcript.added", "output_transcript.added"):
            events = good_case("silence") + [event("provider", 5000, type=kind, item={"text": "Hi"})]
            self.check_failure("silence", events,
                               "user transcript" if kind.startswith("input") else "unsolicited")

    def test_suppressed_audio_is_not_silence(self):
        events = good_case("silence")
        events[-1]["data"]["decoded_active"] = 200
        self.check_failure("silence", events, "decoded or played")

    def test_missing_media_is_not_silence(self):
        events = [entry for entry in good_case("silence") if entry["kind"] != "media_ready"]
        self.check_failure("silence", events, "media never")
        events = good_case("silence")
        events[-1]["data"]["captured_frames"] = 480
        self.check_failure("silence", events, "ten seconds")

    def test_context_recall_needs_both_new_facts(self):
        events = good_case("recall")
        EVAL.turns(events, "assistant")[0]["data"]["turn"]["transcript"] = "The dial is blue."
        self.check_failure("recall", events, "updated context")

    def test_routine_filler_is_flagged(self):
        events = good_case("recall")
        EVAL.turns(events, "assistant")[0]["data"]["turn"]["transcript"] += " Thanks!"
        self.check_failure("recall", events, "filler")

    def test_unsolicited_startup_audio_fails(self):
        events = good_case("recall") + [event("media", 1000, decoded_active=1)]
        self.check_failure("recall", events, "audio before synthetic")

    def test_delegation_must_be_once_and_correlated(self):
        events = good_case("delegation")
        events.append(copy.deepcopy(EVAL.selected(events, "notice", "voice_handoff")[0]))
        self.check_failure("delegation", events, "exactly one host handoff")
        events = good_case("delegation")
        EVAL.selected(events, "notice", "voice_handoff")[0]["data"]["request"] = "Hello"
        self.check_failure("delegation", events, "lost the requested action")

    def test_cannot_speak_before_result(self):
        events = good_case("delegation") + [
            event("provider", 8000, type="output_transcript.added", item={"text": "I will check"})]
        self.check_failure("delegation", events, "speech before")
        events = good_case("delegation") + [event("media", 8000, decoded_active=12)]
        self.check_failure("delegation", events, "audio before the working")

    def test_queued_acknowledgement_must_be_exercised(self):
        events = [entry for entry in good_case("delegation")
                  if entry["kind"] != "queue_ack_sent"]
        self.check_failure("delegation", events, "queued-work acknowledgement")
        events = good_case("delegation")
        EVAL.selected(events, "queue_ack_sent")[0]["ms"] = 9500
        self.check_failure("delegation", events, "host waiting interval")

    def test_earlier_answer_cannot_satisfy_barge_result(self):
        events = good_case("barge")
        events = [entry for entry in events if not (
            entry["kind"] == "provider" and entry["data"].get("type") == "turn.created" and
            entry["data"]["turn"].get("id") == "reply")]
        self.check_failure("barge", events, "returned battery fact")

    def test_barge_backchannel_and_fragmented_handoff_fail(self):
        events = good_case("barge") + [turn(6500, "assistant", "Mm-hmm.", "backchannel")]
        self.check_failure("barge", events, "extra speech is filler")
        events = good_case("barge")
        EVAL.selected(events, "notice", "voice_handoff")[0]["data"]["request"] = "Battery type"
        self.check_failure("barge", events, "lost the requested action")

    def test_pause_stays_unqualified_even_with_passing_local_interrupt(self):
        result = EVAL.assess("barge", good_case("barge"), 0)
        self.assertTrue(result["passed"])
        self.assertEqual(result["diagnostic"]["provider_generation_pause"], "unqualified")
        self.assertEqual(result["diagnostic"]["decoded_active_while_listening"], 300)

    def test_slow_interrupt_and_playing_during_speech_fail(self):
        events = good_case("barge")
        EVAL.selected(events, "notice", "voice_interrupted")[0]["ms"] = 5600
        self.check_failure("barge", events, "over 500")
        events = good_case("barge")
        EVAL.selected(events, "media")[1]["data"]["played_active"] = 101
        self.check_failure("barge", events, "during confirmed")

    def test_missing_listening_measurement_cannot_pass(self):
        events = [entry for entry in good_case("barge") if entry["kind"] != "media"]
        self.check_failure("barge", events, "no measured local listening")

    def test_protocol_error_fails(self):
        events = good_case("recall") + [event("provider", 3000, type="error")]
        self.check_failure("recall", events, "provider reported")


class Runner(unittest.TestCase):
    def fixtures(self, directory):
        directory.mkdir()
        manifest = {"format": "s16le", "rate": 24000, "channels": 1, "fixtures": {}}
        for name, text in EVAL.PROMPTS.items():
            pcm = directory / (name + ".pcm")
            pcm.write_bytes(b"\x01\x00" * 4800)
            manifest["fixtures"][name] = {"text": text, "sha256": EVAL.digest(pcm), "bytes": 9600}
        EVAL.write_json(directory / "manifest.json", manifest)
        return manifest

    def command(self, directory, driver, output):
        config = directory / "config.ini"
        config.write_text("# unused by the offline child\n")
        return [sys.executable, str(ROOT / "tools/voice_eval.py"), "run", "--allow-live",
                "--driver", str(driver), "--config", str(config), "--state-root", str(directory),
                "--fixtures", str(directory / "fixtures"), "--output", str(output),
                "--case", "silence"]

    def test_requires_opt_in_before_any_file_or_network_use(self):
        args = mock.Mock(allow_live=False)
        with mock.patch.object(EVAL, "validate_fixtures") as fixtures:
            with self.assertRaisesRegex(ValueError, "--allow-live"):
                EVAL.run(args)
            fixtures.assert_not_called()

    def test_timeout_terminates_kills_and_reaps_child(self):
        child = mock.Mock()
        child.wait.side_effect = [subprocess.TimeoutExpired("probe", 80),
                                  subprocess.TimeoutExpired("probe", 5), -9]
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary)
            with mock.patch.object(EVAL.subprocess, "Popen", return_value=child):
                with self.assertRaises(subprocess.TimeoutExpired):
                    EVAL.run_driver(["probe"], path / "events", path / "stderr")
        child.send_signal.assert_called_once()
        child.kill.assert_called_once()
        self.assertEqual(child.wait.call_count, 3)

    def test_bad_evidence_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "events"
            path.write_text(json.dumps(event("media", 2)) + "\n" +
                            json.dumps(event("media", 1)) + "\n")
            with self.assertRaisesRegex(ValueError, "out-of-order"):
                EVAL.read_events(path)
            path.write_text('{"kind":')
            with self.assertRaises(ValueError):
                EVAL.read_events(path)

    def test_changed_synthetic_fixture_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary) / "fixtures"
            manifest = self.fixtures(directory)
            self.assertEqual(EVAL.validate_fixtures(directory), manifest)
            (directory / "recall.pcm").write_bytes(b"\x02\x00" * 4800)
            with self.assertRaisesRegex(ValueError, "changed synthetic"):
                EVAL.validate_fixtures(directory)

    def test_actual_runner_retains_private_report_without_overwriting(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.fixtures(directory / "fixtures")
            driver = directory / "driver"
            lines = "".join(json.dumps(entry) + "\n" for entry in good_case("silence"))
            driver.write_text(f"#!{sys.executable}\nprint({lines!r}, end='')\n")
            driver.chmod(0o700)
            output = directory / "evidence"
            command = self.command(directory, driver, output)
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads((output / "report.json").read_text())
            self.assertTrue(report["passed_behavior_checks"])
            self.assertEqual(report["driver_sha256"], EVAL.digest(driver))
            self.assertTrue(report["limitations"])
            self.assertEqual(output.stat().st_mode & 0o777, 0o700)
            self.assertEqual((output / "report.json").stat().st_mode & 0o777, 0o600)
            before = (output / "report.json").read_bytes()
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 2)
            self.assertEqual((output / "report.json").read_bytes(), before)

    def test_sigterm_cancels_and_reaps_actual_child(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.fixtures(directory / "fixtures")
            driver = directory / "driver"
            pidfile = directory / "child.pid"
            driver.write_text(f"#!{sys.executable}\nimport os, time\n"
                              f"open({str(pidfile)!r}, 'w').write(str(os.getpid()))\n"
                              "time.sleep(3600)\n")
            driver.chmod(0o700)
            output = directory / "evidence"
            runner = subprocess.Popen(self.command(directory, driver, output),
                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            child_pid = None
            try:
                until = time.monotonic() + 5
                while not pidfile.exists() and time.monotonic() < until:
                    time.sleep(0.01)
                self.assertTrue(pidfile.exists())
                child_pid = int(pidfile.read_text())
                runner.send_signal(signal.SIGTERM)
                runner.communicate(timeout=10)
                self.assertEqual(runner.returncode, 1)
                report = json.loads((output / "report.json").read_text())
                self.assertFalse(report["complete"])
                self.assertFalse(report["passed_behavior_checks"])
                with self.assertRaises(ProcessLookupError):
                    os.kill(child_pid, 0)
            finally:
                if runner.poll() is None:
                    runner.kill()
                    runner.communicate()
                if child_pid:
                    try:
                        os.kill(child_pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass

    def test_cli_help_and_missing_opt_in_are_offline(self):
        result = subprocess.run([sys.executable, str(ROOT / "tools/voice_eval.py"), "--help"],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        result = subprocess.run([
            sys.executable, str(ROOT / "tools/voice_eval.py"), "run", "--config", "absent",
            "--state-root", "absent", "--fixtures", "absent", "--output", "absent",
        ], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 2)
        self.assertIn("--allow-live", result.stderr)


if __name__ == "__main__":
    unittest.main()
