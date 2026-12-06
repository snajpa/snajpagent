#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Offline assertions for the full-owner evaluation; no provider or device calls."""

import copy
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import voice_owner_eval as owner


def voice(**event):
    return {"type": "voice_event", "data": {"event": event}}


def complete():
    return [
        {"type": "response_started"},
        voice(type="voice_started"),
        voice(type="voice_response", operation="working_request",
              source={"call_id": "call-one", "request": "Inspect the Copper Otter battery"}),
        {"type": "response_started"},
        voice(type="voice_result", call_id="call-one", status="completed", text=owner.ANSWER),
        voice(type="voice_transcript", speaker="assistant", text="The battery is a CR2032."),
    ]


class OwnerEvaluationTests(unittest.TestCase):
    def test_complete_real_working_path(self):
        report = owner.assess(complete(), [{}, {}], 0, 9600, 1200)
        self.assertTrue(report["passed"], report)

    def test_handoff_acknowledgement_before_result_fails(self):
        records = complete()
        records.insert(3, voice(type="voice_transcript", speaker="assistant",
                                text="I'll check that now."))
        self.assertFalse(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"])

    def test_resident_media_requires_the_complete_contiguous_result(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            pcm = b"\x01\x00\x02\x00\x03\x00\x04\x00"
            (root / "resident-output-2.pcm").write_bytes(pcm)
            events = [{"kind": "synthesized", "item_id": "resident-output-2", "frames": 4},
                      {"kind": "output_delivered", "item_id": "resident-output-2", "frames": 4},
                      {"kind": "owner_exit", "status": 0}]
            (root / "resident-events.jsonl").write_text(
                "\n".join(json.dumps(e) for e in events) + "\n")
            for rendered, accepted in ((bytes(8) + pcm + bytes(8), True),
                                       (pcm[:-2], False), (pcm + pcm, False),
                                       (pcm[:4] + bytes(2) + pcm[4:], False)):
                with self.subTest(rendered=rendered):
                    (root / "rendered.pcm").write_bytes(rendered)
                    self.assertEqual(owner.resident_media(root)["passed"], accepted)
            (root / "rendered.pcm").write_bytes(pcm)
            events.insert(1, {"kind": "output_paused"})
            (root / "resident-events.jsonl").write_text(
                "\n".join(json.dumps(e) for e in events) + "\n")
            self.assertFalse(owner.resident_media(root)["passed"])

    def test_spoken_battery_formatting_preserves_fact(self):
        for text, accepted in (("CR 2032", True), ("CR-2032", True), ("cr2032", True),
                               ("CR twenty thirty-two", True), ("C R two zero three two", True),
                               ("CR20320", False), ("CR2025", False),
                               ("CR twenty thirty-five", False)):
            with self.subTest(text=text):
                records = complete()
                records[-1]["data"]["event"]["text"] = "It uses a " + text + " battery."
                self.assertEqual(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"],
                                 accepted)

    def test_admission_without_http_is_not_completion(self):
        records = complete()
        records.pop(3)
        self.assertFalse(owner.assess(records, [{}], 0, 9600, 1200)["passed"])

    def test_wrong_result_identity(self):
        records = complete()
        records[4]["data"]["event"]["call_id"] = "older-call"
        self.assertFalse(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"])

    def test_old_answer_cannot_satisfy_new_result(self):
        records = complete()
        records[4], records[5] = records[5], records[4]
        self.assertFalse(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"])

    def test_no_result_playback_or_finished_child(self):
        for index in (1, 2, 4, 5):
            with self.subTest(missing=index):
                records = complete()
                records.pop(index)
                self.assertFalse(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"])
        self.assertFalse(owner.assess(complete(), [{}, {}], None, 9600, 1200)["passed"])
        self.assertFalse(owner.assess(complete(), [{}, {}], 0, 0, 0)["passed"])
        self.assertFalse(owner.assess(complete(), [{}, {}], 0, 9600, 0)["passed"])

    def test_retry_or_changed_request_fails(self):
        records = complete()
        records.append(copy.deepcopy(records[1]))
        self.assertFalse(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"])
        records = complete()
        records[2]["data"]["event"]["source"]["request"] = "unrelated work"
        self.assertFalse(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"])

    def test_explicit_opt_in_before_effects(self):
        with self.assertRaisesRegex(ValueError, "allow-live"):
            owner.run(SimpleNamespace(allow_live=False))

    def test_configuration_references_and_synthetic_working_route(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "config.ini"
            path.write_text("[audio]\nprovider=selected\nvoice=cove\n"
                            "[provider selected]\nbase_url=http://localhost/backend-api/codex\n"
                            "api_key=${VOICE_TEST_KEY}\n")
            config = owner.configuration(path, "-", 1234)
            self.assertEqual(config["provider selected"]["api_key"], "${VOICE_TEST_KEY}")
            self.assertEqual(config["provider owner-fixture"]["base_url"],
                             "http://127.0.0.1:1234/v1")
            self.assertEqual(config["agent"]["read_agents_md"], "false")
            self.assertEqual(config["agent"]["model"], "host-model")
            path.write_text(path.read_text().replace("${VOICE_TEST_KEY}", '"literal-secret"'))
            with self.assertRaisesRegex(ValueError, "reference"):
                owner.configuration(path, "-", 1234)

    def test_file_key_reference_keeps_contents_out_of_config(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "credential").write_text("private-test-key")
            path = root / "config.ini"
            path.write_text("[provider voice]\napi_key=credential\n")
            config = owner.configuration(path, "voice", 1234)
            self.assertEqual(config["provider voice"]["api_key"],
                             str((root / "credential").resolve()))
            self.assertNotIn("private-test-key", str(dict(config["provider voice"])))

    def test_fixture_teardown_failure_still_writes_report(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            driver, reader, config = (root / name for name in ("driver", "reader", "config"))
            for path in (driver, reader, config):
                path.write_bytes(b"fixture")
            fixtures = root / "fixtures"
            fixtures.mkdir()
            (fixtures / "delegation.pcm").write_bytes(bytes(960))
            args = SimpleNamespace(allow_live=True, driver=driver, reader=reader,
                                   config=config, fixtures=fixtures, output=root / "result",
                                   provider="-")
            provider = mock.Mock(port=1, failure=AssertionError("fixture failure"))
            provider.close.side_effect = AssertionError("fixture close failed")
            with mock.patch.object(owner.voice_eval, "validate_fixtures"), \
                    mock.patch.object(owner.harness, "FakeResponses", return_value=provider), \
                    mock.patch.object(owner, "configuration", side_effect=ValueError("setup")):
                self.assertEqual(owner.run(args), 1)
            report = json.loads((args.output / "report.json").read_text())
            self.assertFalse(report["passed"])
            self.assertIn("setup", report["runner_failure"])
            self.assertIn("close failed", report["fixture_close_failure"])
            provider.close.assert_called_once()

    def test_resident_stored_login_and_separate_recognizer(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            assets = root / "assets"
            assets.mkdir()
            (assets / "manifest.json").write_text("{}")
            (root / "recognition-key").write_text("private-test-key")
            path = root / "config.ini"
            path.write_text("[audio]\nprovider=conversation\n"
                            "conversation_model=fixture-model\n"
                            f"voice_assets={assets}\nprovider_transcription=true\n"
                            "transcription_provider=recognizer\n"
                            "[provider conversation]\nauth=codex_token\n"
                            "base_url=https://example.invalid/backend-api/codex\n"
                            "[provider recognizer]\napi_key=recognition-key\n"
                            "base_url=https://recognition.invalid/v1\n")
            config = owner.configuration(path, "-", 1234)
            self.assertEqual(config["audio"]["provider"], "conversation")
            self.assertEqual(config["provider conversation"]["auth"], "codex_token")
            self.assertNotIn("api_key", config["provider conversation"])
            self.assertEqual(config["audio"]["transcription_provider"], "recognizer")
            self.assertEqual(config["provider recognizer"]["api_key"],
                             str((root / "recognition-key").resolve()))
            self.assertEqual(config["skills"]["roots"], "[]")
            self.assertEqual(config["agent"]["retry_auto"], "false")
            self.assertNotIn("private-test-key", str({s: dict(config[s]) for s in config}))

    def test_only_the_new_owned_journal_is_selected(self):
        state = Path("/fixture-state")
        previous = {"a" * 32}
        for session in ("a" * 32, "", "../private", "Z" * 32):
            with self.assertRaisesRegex(ValueError, "fresh synthetic"):
                owner.fresh_journal(state, session, previous)
        self.assertEqual(owner.fresh_journal(state, "b" * 32, previous),
                         state / "sessions" / ("b" * 32) / "journal.bin")

    def test_stored_login_needs_explicit_state_root_before_launch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            driver, reader, path = (root / name for name in ("driver", "reader", "config"))
            driver.write_bytes(b"fixture")
            reader.write_bytes(b"fixture")
            path.write_text("[audio]\nprovider=voice\n"
                            "[provider voice]\nauth=codex_token\n")
            fixtures = root / "fixtures"
            fixtures.mkdir()
            (fixtures / "delegation.pcm").write_bytes(bytes(960))
            args = SimpleNamespace(allow_live=True, driver=driver, reader=reader,
                                   config=path, fixtures=fixtures, output=root / "result", provider="-")
            provider = mock.Mock(port=1, failure=None)
            with mock.patch.object(owner.voice_eval, "validate_fixtures"), \
                    mock.patch.object(owner.harness, "FakeResponses", return_value=provider), \
                    mock.patch.object(owner.subprocess, "Popen") as launch:
                self.assertEqual(owner.run(args), 1)
                launch.assert_not_called()
            report = json.loads((args.output / "report.json").read_text())
            self.assertIn("--state-root", report["runner_failure"])
            self.assertFalse(report["passed"])

    def test_resident_recognizer_requires_its_own_safe_reference(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "config.ini"
            path.write_text("[audio]\nprovider=voice\ntranscription_provider=recognizer\n"
                            "[provider voice]\napi_key=${VOICE_TEST_KEY}\n"
                            "[provider recognizer]\napi_key=\"private-literal\"\n")
            with self.assertRaisesRegex(ValueError, "reference"):
                owner.configuration(path, "-", 1234)

    def test_synthetic_working_provider_cannot_replace_a_selected_route(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "config.ini"
            path.write_text("[audio]\nprovider=owner-fixture\n"
                            "[provider owner-fixture]\napi_key=${VOICE_TEST_KEY}\n")
            with self.assertRaisesRegex(ValueError, "reserved"):
                owner.configuration(path, "-", 1234)


if __name__ == "__main__":
    unittest.main()
