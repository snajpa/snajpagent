#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Offline assertions for the full-owner evaluation; no provider or device calls."""

import copy
import json
import struct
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
        voice(type="voice_transcript", speaker="user", item_id="user-one",
              text=owner.voice_eval.PROMPTS["delegation"]),
        voice(type="voice_transcript", speaker="assistant", text="The battery is a CR2032."),
    ]


def idle_records(delegated=False):
    text = owner.voice_eval.PROMPTS["recall"]
    records = [{"type": "response_started"}, voice(type="voice_started"),
               voice(type="voice_transcript", speaker="user", item_id="input-1", text=text)]
    if delegated:
        records.extend([
            voice(operation="working_request", source={"input_id": "input-1", "transcript": text,
                  "call_id": "status-call", "request": "Report the current inspection status."}),
            {"type": "response_started"},
            voice(type="voice_result", call_id="status-call", status="completed", text=owner.PENDING),
        ])
    records.append(voice(type="voice_transcript", speaker="assistant", text=owner.PENDING))
    return records


def idle_trace():
    return [
        {"kind": "capture", "time_ms": 1000},
        {"kind": "asr_started", "time_ms": 38000, "first_sample": 0, "through_sample": 593920},
        {"kind": "recognition", "time_ms": 39000, "first_sample": 0, "through_sample": 593920,
         "current": True, "status": 0, "text": owner.voice_eval.PROMPTS["recall"]},
        {"kind": "synthesis_started", "time_ms": 41000},
    ]


def barge_records(clock_work=False):
    first = "Explain in detail how a pendulum clock works."
    second = "Please inspect the Copper Otter project files and report which battery type it uses."
    records = [{"type": "response_started"}, voice(type="voice_started"),
               voice(type="voice_transcript", speaker="user", item_id="input-1", text=first)]
    if clock_work:
        records.extend([
            voice(operation="working_request", source={"input_id": "input-1", "transcript": first,
                  "call_id": "clock-call", "request": first}),
            {"type": "response_started"},
            voice(type="voice_result", call_id="clock-call", status="completed", text=owner.CLOCK_ANSWER),
        ])
    records.extend([
        voice(type="voice_transcript", speaker="assistant", text=owner.CLOCK_ANSWER),
        voice(type="voice_transcript", speaker="user", item_id="input-2", text=second),
        voice(operation="working_request", source={"input_id": "input-2", "transcript": second,
              "call_id": "inspection-call", "request": second}),
        {"type": "response_started"},
        voice(type="voice_result", call_id="inspection-call", status="completed", text=owner.ANSWER),
        voice(type="voice_transcript", speaker="assistant", text="The battery is a CR2032."),
    ])
    return records


def barge_requests(records):
    events = [row["data"]["event"] for row in records if row["type"] == "voice_event"]
    requests = [{"request": {"input": []}}]
    for event in owner.work_requests(events):
        source = event["source"]
        prompt = "Spoken-source text (ASR):\n" + source["transcript"] + \
            "\n\nVoice-model paraphrase:\n" + source["request"]
        requests.append({"request": {"input": [{"role": "user", "content": prompt}]}})
    return requests


def barge_files(root, resume=False, late_speech=False):
    def save(name, values):
        (root / name).write_bytes(struct.pack("<" + "h" * len(values), *values))

    first = [1000, -2000] * 64
    quiet = ([0] * 100 + [3, -4] * 14) if late_speech else [3, -4] * 64
    source = first + [0] * (3200 - len(first))
    source[960:1088] = quiet
    near = [0] * 480 + source
    old, new = [100, -200] * 120, [4000, -5000] * 80
    rendered = [0] * len(near)
    rendered[1400:1520] = old[:120]
    if resume:
        rendered[1700:1820] = old[120:]
    rendered[2000:2160] = new
    microphone = [value + (int(rendered[i - 1440] / 2) if i >= 1440 else 0)
                  for i, value in enumerate(near)]
    for name, values in (("first-input.pcm", first), ("quiet-input.pcm", quiet),
                         ("input.pcm", source), ("rendered.pcm.near", near),
                         ("rendered.pcm.microphone", microphone), ("rendered.pcm", rendered),
                         ("resident-output-1.pcm", old), ("resident-output-2.pcm", new)):
        save(name, values)
    owner.voice_eval.write_json(root / "injection.json", {
        "first_frame": 960, "through_frame": 1088, "output_id": "resident-output-1"})
    action = "resume" if resume else "discard"
    events = [
        {"kind": "output_started", "item_id": "resident-output-1"},
        {"kind": "output_paused", "device_delivered_frames": 120},
        {"kind": "voice_decision", "status": 0, "current": True, "items": [
            {"kind": "assistant", "text": json.dumps({"playback": {
                "action": action, "item_id": "resident-output-1"}})}]},
        {"kind": "output_resumed" if resume else "output_discarded",
         "item_id": "resident-output-1", "device_delivered_frames": 120, "generated_frames": 240},
    ]
    if resume:
        events.append({"kind": "output_delivered", "item_id": "resident-output-1", "frames": 240})
    events.extend([
        {"kind": "output_started", "item_id": "resident-output-2"},
        {"kind": "synthesized", "item_id": "resident-output-2", "frames": 160},
        {"kind": "output_delivered", "item_id": "resident-output-2", "frames": 160},
        {"kind": "owner_exit", "status": 0},
    ])
    (root / "resident-events.jsonl").write_text("\n".join(json.dumps(e) for e in events) + "\n")
    return events


class OwnerEvaluationTests(unittest.TestCase):
    def test_idle_status_can_be_direct_or_correlated(self):
        for delegated in (False, True):
            records = idle_records(delegated)
            report = owner.assess_idle(records, barge_requests(records), 0, idle_trace())
            self.assertTrue(report["passed"], report)
            self.assertTrue(report["recognition_text_matches_fixture"])
        self.assertEqual(owner.fixture_answer({}, 2, "idle"), owner.PENDING)
        for text in ("What’s the status?", "What are we doing\nin this session?"):
            records, trace = idle_records(), idle_trace()
            records[2]["data"]["event"]["text"] = trace[2]["text"] = text
            self.assertTrue(owner.assess_idle(records, [{}], 0, trace)["passed"])

    def test_idle_status_read_is_not_new_work(self):
        records = idle_records()
        records[3:3] = [
            voice(operation="working_request", source={"call_id": "read", "request": ""}),
            voice(operation="interface_tool_started", call_id="read", tool="inspect_session"),
            voice(type="voice_result", call_id="read", status="completed", text=owner.PENDING),
        ]
        self.assertTrue(owner.assess_idle(records, barge_requests(records), 0, idle_trace())["passed"])

    def test_idle_bad_recognition_and_replies_fail(self):
        for defect in ("hallucinated_prefix", "missing_user", "identity", "duplicate_reply",
                       "invented_result", "spoken_result", "not_pending", "no_answer", "working_control"):
            records = idle_records()
            with self.subTest(defect=defect):
                if defect == "hallucinated_prefix":
                    records[2]["data"]["event"]["text"] = "you " + owner.voice_eval.PROMPTS["recall"]
                elif defect == "missing_user":
                    records.pop(2)
                elif defect == "identity":
                    records[2]["data"]["event"]["item_id"] = ""
                elif defect == "duplicate_reply":
                    records.append(copy.deepcopy(records[-1]))
                elif defect == "invented_result":
                    records[-1]["data"]["event"]["text"] = "Pending: we found a CR2032 battery."
                elif defect == "spoken_result":
                    records[-1]["data"]["event"]["text"] = "Pending: we found a C R twenty thirty two."
                elif defect == "not_pending":
                    records[-1]["data"]["event"]["text"] = "It is no longer pending."
                elif defect == "no_answer":
                    records.pop()
                else:
                    records.append(voice(operation="interface_tool_started", tool="interrupt_turn"))
                self.assertFalse(owner.assess_idle(records, [{}], 0, idle_trace())["passed"])

    def test_idle_source_and_premature_activity_fail(self):
        for defect in ("no_capture", "no_recognition", "cropped_start", "cropped_result",
                       "missing_question", "early_recognition", "early_speech", "rewritten_asr"):
            trace = idle_trace()
            with self.subTest(defect=defect):
                if defect == "no_capture":
                    trace.pop(0)
                elif defect == "no_recognition":
                    trace.pop(2)
                elif defect == "cropped_start":
                    trace[1]["first_sample"] = 560000
                elif defect == "cropped_result":
                    trace[2]["first_sample"] = 560000
                elif defect == "missing_question":
                    trace[2]["through_sample"] = 560000
                elif defect == "early_recognition":
                    trace[1]["time_ms"] = 2000
                elif defect == "early_speech":
                    trace[3]["time_ms"] = 2000
                else:
                    trace[2]["text"] = "you was the status"
                self.assertFalse(owner.assess_idle(idle_records(), [{}], 0, trace)["passed"])
        trace = idle_trace()
        trace.insert(2, {"kind": "asr_started", "time_ms": 38500,
                         "first_sample": 580000, "through_sample": 593920})
        self.assertTrue(owner.assess_idle(idle_records(), [{}], 0, trace)["passed"])

    def test_idle_delegation_requires_its_original_source_and_result(self):
        for defect in ("source", "identity", "wire", "result", "old_same_call", "early_reply", "duplicate"):
            records = idle_records(True)
            requests = barge_requests(records)
            with self.subTest(defect=defect):
                if defect == "source":
                    records[3]["data"]["event"]["source"]["transcript"] = "A guessed question."
                elif defect == "identity":
                    records[3]["data"]["event"]["source"]["input_id"] = "old-input"
                elif defect == "wire":
                    requests[-1]["request"]["input"][-1]["content"] += " silently changed"
                elif defect == "result":
                    records[5]["data"]["event"]["call_id"] = "old-call"
                elif defect == "old_same_call":
                    records.insert(3, records.pop(5))
                elif defect == "early_reply":
                    records.insert(5, records.pop())
                else:
                    records.insert(4, copy.deepcopy(records[3]))
                self.assertFalse(owner.assess_idle(records, requests, 0, idle_trace())["passed"])

    def test_idle_cli_selects_existing_owner_runner(self):
        argv = ["voice_eval.py", "owner", "--allow-live", "--case", "idle", "--config", "profile",
                "--fixtures", "fixtures", "--output", "result"]
        with mock.patch.object(sys, "argv", argv), mock.patch.object(owner, "run", return_value=0) as run, \
                mock.patch.object(owner.voice_eval.os, "umask"), \
                mock.patch.object(owner.voice_eval.signal, "signal"):
            self.assertEqual(owner.voice_eval.main(), 0)
        self.assertEqual(run.call_args.args[0].case, "idle")

    def test_complete_real_working_path(self):
        report = owner.assess(complete(), [{}, {}], 0, 9600, 1200)
        self.assertTrue(report["passed"], report)

    def test_correct_words_in_a_paraphrase_cannot_fix_the_recognized_subject(self):
        records = complete()
        records[2]["data"]["event"]["source"]["request"] = (
            "Inspect the Caperator battery; do not assume that is Copper Otter.")
        records[5]["data"]["event"]["text"] = (
            "Inspect the Caperator project and report its battery type.")
        report = owner.assess(records, [{}, {}], 0, 9600, 1200)
        self.assertFalse(report["passed"], report)

    def test_barge_handoffs_allow_a_fresh_clock_request(self):
        for clock_work in (False, True):
            records = barge_records(clock_work)
            report = owner.assess_barge(records, barge_requests(records), 0)
            self.assertTrue(report["passed"], report)

    def test_owner_inspection_read_is_not_an_extra_working_turn(self):
        records = complete()
        records[2:2] = [
            voice(operation="working_request", source={"call_id": "read-call", "request": ""}),
            voice(operation="interface_tool_started", call_id="read-call", tool="inspect_session"),
            voice(type="voice_result", call_id="read-call", status="completed", text="Idle."),
        ]
        self.assertTrue(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"])

    def test_barge_inspection_read_preserves_the_single_action(self):
        records = barge_records()
        source = copy.deepcopy(records[5]["data"]["event"]["source"])
        source.update(call_id="read-call", request="")
        records[5:5] = [
            voice(operation="working_request", source=source),
            voice(operation="interface_tool_started", call_id="read-call", tool="inspect_session"),
            voice(type="voice_result", call_id="read-call", status="completed", text="Idle."),
        ]
        self.assertTrue(owner.assess_barge(records, barge_requests(records), 0)["passed"])

    def test_barge_work_rejects_lost_source_duplicate_and_stale_result(self):
        for defect in ("source", "identity", "duplicate", "result", "early_speech", "missing_user"):
            records = barge_records()
            requests = barge_requests(records)
            with self.subTest(defect=defect):
                if defect == "source":
                    records[5]["data"]["event"]["source"]["transcript"] = "Only a guessed suffix."
                elif defect == "identity":
                    records[5]["data"]["event"]["source"]["input_id"] = "older-input"
                elif defect == "duplicate":
                    records.insert(6, copy.deepcopy(records[5]))
                elif defect == "result":
                    records[7]["data"]["event"]["call_id"] = "older-call"
                elif defect == "early_speech":
                    records.insert(7, voice(type="voice_transcript", speaker="assistant",
                                            text="I'll inspect that."))
                else:
                    records.pop(4)
                self.assertFalse(owner.assess_barge(records, requests, 0)["passed"])

    def test_barge_fixture_uses_latest_spoken_source(self):
        def request(text, paraphrase=""):
            return {"role": "user", "content": "Spoken-source text (ASR):\n" + text +
                    "\n\nVoice-model paraphrase:\n" + paraphrase}
        clock = request("Explain a pendulum clock.", "The Copper Otter battery is pending.")
        battery = request("Inspect the Copper Otter project files for the battery type.")
        self.assertEqual(owner.fixture_answer({"input": [battery, clock]}, 2, "barge"),
                         owner.CLOCK_ANSWER)
        self.assertEqual(owner.fixture_answer({"input": [clock, battery]}, 3, "barge"), owner.ANSWER)
        with self.assertRaisesRegex(ValueError, "unexpected synthetic"):
            owner.fixture_answer({"input": [battery, request("Unrelated work.")]}, 3, "barge")

    def test_barge_spelling_variation_preserves_source_and_grounded_subject(self):
        records = barge_records()
        spoken = records[4]["data"]["event"]["text"].replace("Copper Otter", "Copperotta")
        records[4]["data"]["event"]["text"] = spoken
        source = records[5]["data"]["event"]["source"]
        source["transcript"] = spoken
        source["request"] = "Inspect the project files. Earlier context names Copper Otter; " \
            "report its battery type."
        requests = barge_requests(records)
        self.assertEqual(owner.fixture_answer(requests[-1]["request"], 2, "barge"), owner.ANSWER)
        report = owner.assess_barge(records, requests, 0)
        self.assertTrue(report["passed"], report)
        self.assertFalse(report["recognition_text_matches_fixture"])
        self.assertEqual(source["transcript"], spoken)
        # A silent rewrite of ASR on the working wire is still a failure.
        requests[-1]["request"]["input"][-1]["content"] = \
            requests[-1]["request"]["input"][-1]["content"].replace("Copperotta", "Copper Otter")
        self.assertFalse(owner.assess_barge(records, requests, 0)["passed"])
        source["request"] = "Inspect the project files and report the battery type."
        self.assertFalse(owner.assess_barge(records, barge_requests(records), 0)["passed"])

    def test_quiet_stimulus_scales_signed_samples_without_changing_original(self):
        values = [-32768, -129, -128, -127, 0, 127, 128, 32767]
        raw = struct.pack("<8h", *values)
        self.assertEqual(list(owner.pcm_values(owner.quiet_pcm(raw))),
                         [-256, -1, -1, 0, 0, 0, 1, 255])
        self.assertEqual(list(owner.pcm_values(raw)), values)

    def test_live_trace_ignores_only_unfinished_utf8_event(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "resident-events.jsonl"
            path.write_bytes(b'{"kind":"capture"}\n{"text":"\xc3')
            self.assertEqual(owner.resident_events(root, complete=False), [{"kind": "capture"}])
            with self.assertRaisesRegex(ValueError, "partial"):
                owner.resident_events(root)
            with path.open("ab") as stream:
                stream.write(b'\xa9"}\n')
            self.assertEqual(owner.resident_events(root)[1]["text"], "é")

    def test_injection_changes_only_future_prepared_source(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            first = b"\x01\x00" * 480
            original = first + bytes(120000 - len(first))
            (root / "first-input.pcm").write_bytes(first)
            (root / "input.pcm").write_bytes(original)
            trace = [{"kind": "output_started", "item_id": "resident-output-1"},
                     {"kind": "capture", "position": 24000, "frames": 480}]
            quiet = b"\x02\x00" * 480
            injection = owner.inject_barge(root, trace, quiet)
            at = injection["first_frame"] * 2
            self.assertEqual((root / "input.pcm").read_bytes(),
                             original[:at] + quiet + original[at + len(quiet):])
            self.assertGreaterEqual(injection["first_frame"], 24480 + 24000)

    def test_barge_media_preserves_initial_mute_and_explicit_dispositions(self):
        for resume in (False, True):
            with tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                barge_files(root, resume=resume)
                report = owner.barge_media(root)
                self.assertTrue(report["passed"], report)
                self.assertEqual(report["initial_muted_frames"], 480)
                self.assertEqual(report["nonzero_overlap_samples"], 80)
                self.assertEqual(report["dispositions"][0]["action"],
                                 "resume" if resume else "discard")

    def test_barge_insertion_overlap_without_speech_overlap_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            barge_files(root, late_speech=True)
            report = owner.barge_media(root)
            self.assertFalse(report["passed"])
            self.assertEqual(report["nonzero_overlap_samples"], 0)

    def test_barge_media_rejects_unconfirmed_disposition_and_media_loss(self):
        for defect in ("no_decision", "wrong_id", "stale_decision", "lost_tail", "extra_audio",
                       "source", "feedback", "false_pause"):
            with self.subTest(defect=defect), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                events = barge_files(root)
                if defect == "no_decision":
                    events.pop(2)
                elif defect == "wrong_id":
                    events[2]["items"][0]["text"] = json.dumps({"playback": {
                        "action": "discard", "item_id": "resident-output-99"}})
                elif defect == "stale_decision":
                    events[2]["current"] = False
                elif defect == "false_pause":
                    events.insert(2, copy.deepcopy(events[1]))
                else:
                    name = {"source": "rendered.pcm.near", "feedback": "rendered.pcm.microphone"}.get(
                        defect, "rendered.pcm")
                    data = bytearray((root / name).read_bytes())
                    index = 2159 * 2 if defect == "lost_tail" else 1800 * 2
                    data[index] ^= 1
                    (root / name).write_bytes(data)
                (root / "resident-events.jsonl").write_text(
                    "\n".join(json.dumps(e) for e in events) + "\n")
                self.assertFalse(owner.barge_media(root)["passed"])

    def test_barge_rejects_an_extra_spoken_reply(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            events = barge_files(root)
            extra = struct.pack("<80h", *([600, -700] * 40))
            (root / "resident-output-3.pcm").write_bytes(extra)
            rendered = bytearray((root / "rendered.pcm").read_bytes())
            rendered[2400 * 2:2480 * 2] = extra
            (root / "rendered.pcm").write_bytes(rendered)
            events[-1:-1] = [{"kind": "output_started", "item_id": "resident-output-3"},
                             {"kind": "output_delivered", "item_id": "resident-output-3", "frames": 80}]
            (root / "resident-events.jsonl").write_text(
                "\n".join(json.dumps(e) for e in events) + "\n")
            self.assertFalse(owner.barge_media(root)["passed"])

    def test_barge_resume_cannot_lose_or_repeat_the_unheard_tail(self):
        for repeat in (False, True):
            with self.subTest(repeat=repeat), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                barge_files(root, resume=True)
                data = bytearray((root / "rendered.pcm").read_bytes())
                if repeat:
                    data[1580 * 2:1700 * 2] = (root / "resident-output-1.pcm").read_bytes()[:240]
                else:
                    data[1700 * 2:1820 * 2] = bytes(240)
                (root / "rendered.pcm").write_bytes(data)
                self.assertFalse(owner.barge_media(root)["passed"])

    def test_barge_requires_unheard_speech_not_only_silent_padding(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            barge_files(root)
            old = (root / "resident-output-1.pcm").read_bytes()
            (root / "resident-output-1.pcm").write_bytes(old[:240] + bytes(240))
            self.assertFalse(owner.barge_media(root)["passed"])

    def test_barge_does_not_authorize_interrupting_the_working_turn(self):
        records = barge_records()
        records.append(voice(operation="interface_tool_started", tool="interrupt_turn"))
        self.assertFalse(owner.assess_barge(records, barge_requests(records), 0)["passed"])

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
        records[4], records[-1] = records[-1], records[4]
        self.assertFalse(owner.assess(records, [{}, {}], 0, 9600, 1200)["passed"])

    def test_no_result_playback_or_finished_child(self):
        for index in (1, 2, 4, 5, 6):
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

    def test_native_profile_cannot_start_resident_only_cases(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            driver, reader, path = (root / name for name in ("driver", "reader", "config"))
            driver.write_bytes(b"fixture")
            reader.write_bytes(b"fixture")
            path.write_text("[audio]\nprovider=voice\n"
                            "[provider voice]\napi_key=${VOICE_TEST_KEY}\n")
            fixtures = root / "fixtures"
            fixtures.mkdir()
            for name in ("delegation", "barge", "recall"):
                (fixtures / (name + ".pcm")).write_bytes(b"\x80\x00" * 480)
            for case in ("barge", "idle"):
                args = SimpleNamespace(allow_live=True, driver=driver, reader=reader,
                                       config=path, fixtures=fixtures, output=root / case,
                                       provider="-", case=case)
                provider = mock.Mock(port=1, failure=None)
                with mock.patch.object(owner.voice_eval, "validate_fixtures"), \
                        mock.patch.object(owner.harness, "FakeResponses", return_value=provider), \
                        mock.patch.object(owner.subprocess, "Popen") as launch:
                    self.assertEqual(owner.run(args), 1)
                    launch.assert_not_called()
                report = json.loads((args.output / "report.json").read_text())
                self.assertIn("requires a resident", report["runner_failure"])
                self.assertFalse(report["passed"])
                self.assertTrue((args.output / "events.json").is_file())
                if case == "idle":
                    pcm = (args.output / "input.pcm").read_bytes()
                    self.assertEqual(pcm, bytes(35 * 48000) + (fixtures / "recall.pcm").read_bytes())
                    self.assertEqual(report["observation_seconds"], 70)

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
