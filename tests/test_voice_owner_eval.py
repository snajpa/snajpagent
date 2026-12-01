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
            self.assertEqual(config["provider voice-eval"]["api_key"], "${VOICE_TEST_KEY}")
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
            self.assertEqual(config["provider voice-eval"]["api_key"],
                             str((root / "credential").resolve()))
            self.assertNotIn("private-test-key", str(dict(config["provider voice-eval"])))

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


if __name__ == "__main__":
    unittest.main()
