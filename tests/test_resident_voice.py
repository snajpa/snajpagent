#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Opt-in resident voice test through the actual CLI and file audio device."""

import array
import configparser
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import signal
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

import tmux_terminal as harness
import store_history


def retained_stream(rendered, generated, events):
    pauses = [event for event in events if event["kind"] == "output_paused"]
    cuts = [0] + [event["device_delivered_frames"] * 2 for event in pauses] + [len(generated)]
    if not generated or cuts != sorted(cuts):
        return False
    position = 0
    for first, last in zip(cuts, cuts[1:]):
        if first == last:
            continue
        offset = rendered.find(generated[first:last], position)
        if offset < position or any(rendered[position:offset]):
            return False
        position = offset + last - first
    return not any(rendered[position:])


def run(driver, synthesizer, assets, mode):
    cold_echo = mode == "cold-echo"
    read_chain = mode in ("inspect-resume", "inspect-replace")
    capture_fault = mode in ("capture-pending", "capture-muted", "capture-muted-startup")
    provider_control = capture_fault or mode in ("mute-provider", "off-provider")
    asr_control = mode in ("mute-asr", "off-asr")
    synthesis_control = mode in ("mute-synthesis", "off-synthesis")
    exit_control = mode == "exit-capture"
    capture_control = mode in ("mute-capture", "off-capture", "exit-capture")
    capture_playback = mode == "playback-capture"
    lifecycle_control = provider_control or asr_control or synthesis_control or capture_control
    context_case = mode in ("context-budget", "context-invalid", "context-still-large",
                           "context-estimate", "context-late-result")
    root = Path(tempfile.mkdtemp(prefix="resident-voice-check.", dir="build")).resolve()
    state = Path(tempfile.mkdtemp(prefix="sjrv.", dir=Path("/tmp").resolve()))
    root.chmod(0o700)
    state.chmod(0o700)
    shutil.copy2(Path(__file__).resolve().with_name("test_store"), root / "history-reader")
    store_history.READER = root / "history-reader"
    work_case = mode in ("work", "asr-correction", "late-result", "stale-source", "unclear-source",
                        "context-late-result", "capture-pending", "capture-muted")
    question_text = ("Please inspect the clock label and report its battery type."
                     if work_case else "What is two plus two?")
    question = b""
    if not capture_control:
        subprocess.run([str(synthesizer), str(assets / "speech/config.json"),
                        str(assets / "speech/alba.safetensors"), str(root), "fixture",
                        question_text], check=True, timeout=120)
        question = (root / "fixture.pcm").read_bytes()
        assert 0 < len(question) < 6 * 24000 * 2
    expected = b""
    if mode == "no-diagnostics" or capture_playback or cold_echo:
        (root / "expected").mkdir()
        subprocess.run([str(synthesizer), str(assets / "speech/config.json"),
                        str(assets / "speech/alba.safetensors"), str(root / "expected"),
                        "fixture", "Two plus two is four."], check=True, timeout=120)
        expected = (root / "expected/fixture.pcm").read_bytes()
    correction = question
    if context_case or mode in ("stale-source", "unclear-source", "resume-result", "working-window"):
        (root / "correction").mkdir()
        correction_text = "Actually, cancel that request. Do not inspect anything."
        if mode == "context-late-result":
            correction_text = "What is two plus two?"
        elif mode == "working-window" or context_case:
            correction_text = "What was the diagnostic word?"
        elif mode == "resume-result":
            correction_text = "Sorry, please continue."
        subprocess.run([str(synthesizer), str(assets / "speech/config.json"),
                        str(assets / "speech/alba.safetensors"), str(root / "correction"),
                        "fixture", correction_text],
                       check=True, timeout=120)
        correction = (root / "correction/fixture.pcm").read_bytes()
    input_pcm = bytearray((30 if mode == "working-window" or context_case else 18) * 24000 * 2)
    second_at = (20 if mode == "working-window" or context_case else 6) * 24000 * 2
    single_input = lifecycle_control or mode in (
        "work", "asr-correction", "early-result", "no-diagnostics", "local-secret",
        "background-completion", "capture-overrun", "playback-capture", "cold-echo")
    for start in ([0] if single_input else [0, second_at]):
        pcm = correction if start else question
        input_pcm[start:start + len(pcm)] = pcm
    (root / "input.pcm").write_bytes(input_pcm)
    trace_path = root / "resident-events.jsonl"

    def trace():
        if not trace_path.exists():
            return []
        return [json.loads(line) for line in trace_path.read_text().splitlines(keepends=True)
                if line.endswith("\n")]

    working = voice = None
    requests, voice_requests = [], []
    child = children = None
    master = slave = -1
    failure = None
    fault_ack = None
    fixture_stop = threading.Event()
    provider_waiting = threading.Event()
    control_applied = threading.Event()
    result_reported = threading.Event()
    overlap_requests = []
    count_requests, compact_requests = [], []

    def count_reply(handler, request):
        count_requests.append(request)
        if mode == "context-estimate":
            handler.send_response(404)
            handler.send_header("Content-Length", "0")
            handler.end_headers()
            return
        compacted = any(item.get("type") == "compaction" for item in request.get("input", []))
        fits = not voice_requests or compacted and mode != "context-still-large"
        tokens = 1000 if fits else 34000
        body = json.dumps({"object": "response.input_tokens", "input_tokens": tokens}).encode()
        handler.send_response(200)
        handler.send_header("Content-Type", "application/json")
        handler.send_header("Content-Length", str(len(body)))
        handler.end_headers()
        handler.wfile.write(body)

    def compact_reply(handler, request):
        compact_requests.append(request)
        output = [{"type": "compaction", "encrypted_content": "fixture-opaque-saffron"}]
        if mode == "context-invalid":
            output = []
        body = json.dumps({"object": "response.compaction", "output": output}).encode()
        handler.send_response(200)
        handler.send_header("Content-Type", "application/json")
        handler.send_header("Content-Length", str(len(body)))
        handler.end_headers()
        handler.wfile.write(body)

    def working_reply(handler, request, sequence):
        requests.append(request)
        if mode in ("stale-source", "unclear-source", "early-result", "resume-result",
                    "paused-background") and sequence > 1:
            # The final working message repeats voice_output's result; it is
            # not a new, unrelated claim about a clock inspection.
            body = working.response_body(sequence,
                "The background check is complete. Its diagnostic word is violet.")
            working.reply(handler, body.encode(), close_header=True)
            return
        if mode == "background-completion" and sequence > 1:
            body = working.response_body(sequence, "The background check is complete. Its diagnostic word is violet.")
            working.reply(handler, body.encode(), close_header=True)
            return
        if mode == "context-late-result" and sequence == 2:
            while not fixture_stop.is_set() and not any(
                    event["kind"] == "synthesis_started" for event in trace()):
                time.sleep(0.01)
            if fixture_stop.is_set():
                return
        if mode == "working-window" and sequence > 1:
            text = f"Synthetic progress marker {sequence - 1}. " + ("Retained working detail. " * 300)
            working.reply(handler, working.response_body(sequence, text).encode(), close_header=True)
            return
        if mode in ("stale-source", "unclear-source", "early-result", "resume-result",
                    "paused-background") and sequence == 1:
            trigger = {"stale-source": "fixture_empty_asr", "early-result": "synthesis_started",
                       "unclear-source": "synthesis_started", "resume-result": "output_paused",
                       "paused-background": "fixture_empty_asr"}[mode]
            while not fixture_stop.is_set() and not any(
                    event["kind"] == trigger for event in trace()):
                time.sleep(0.01)
            if fixture_stop.is_set():
                return
            body = working.function_body(sequence, "background-to-voice", "voice_output",
                {"text": "The background check is complete. Its diagnostic word is violet."})
            working.reply(handler, body.encode(), close_header=True)
            return
        text = ("The clock inspection is complete. It uses a CR2032 battery."
                if len(requests) == 2 else "The synthetic task is idle. No inspection ran.")
        body = working.response_body(sequence, text)
        working.reply(handler, body.encode(), close_header=True)

    def voice_reply(handler, request, sequence):
        voice_requests.append(request)
        if mode in ("stale-source", "unclear-source", "early-result", "resume-result",
                    "paused-background") and any(
                        item.get("role") == "assistant" and
                        "The background check is complete. Its diagnostic word is violet." in json.dumps(item)
                        for item in request.get("input", [])):
            assert request["tool_choice"] == "none"
            decision = {"input_state": "open" if mode in ("stale-source", "unclear-source") else "complete",
                        "speech": None, "playback": {"item_id": None, "action": "none"}}
            voice.reply(handler, voice.response_body(sequence, json.dumps(decision)).encode(), close_header=True)
            return
        if mode == "background-completion" and sequence > 1:
            assert "diagnostic word is violet" in json.dumps(request["input"])
            assert any(event["kind"] == "output_delivered" for event in trace())
            assert request["tool_choice"] == "none"
            body = voice.response_body(sequence, json.dumps({"input_state": "complete",
                "speech": "The background check is complete. Its diagnostic word is violet.",
                "playback": {"item_id": None, "action": "none"}}))
            voice.reply(handler, body.encode(), close_header=True)
            return
        if read_chain and sequence > 1:
            states = []
            for item in request.get("input", []):
                if item.get("role") != "developer" or not isinstance(item.get("content"), list):
                    continue
                for part in item["content"]:
                    try:
                        value = json.loads(part.get("text", ""))
                    except ValueError:
                        continue
                    if isinstance(value, dict):
                        states.append(value)
            playback = next(value for value in states if value.get("kind") == "playback_state")
            assert playback["paused"] and playback["item_id"] == "resident-output-1"
            results = [json.loads(item["output"]) for item in request["input"]
                       if item.get("type") == "function_call_output"]
            if sequence > 2:
                result = next(value for value in results if value["tool"] == "inspect_session")
                assert result["terminal"] and result["originating_input_id"] == "resident-input-2"
                context = json.loads(result["output"])
                assert context["kind"] == "session_context" and not context["provider_responding"]
            if sequence == 2 or mode == "inspect-replace" and sequence == 3:
                tool = "inspect_session" if sequence == 2 else "read_working_history"
                body = voice.function_body(sequence, "paused-" + tool, tool, {})
            else:
                replacement = mode == "inspect-replace"
                if replacement:
                    result = next(value for value in results
                                  if value["tool"] == "read_working_history")
                    assert result["terminal"] and "synthetic" in result["output"].lower()
                decision = {"input_state": "complete",
                            "speech": "The working agent is idle." if replacement else None,
                            "playback": {"item_id": playback["item_id"],
                                         "action": "discard" if replacement else "resume"}}
                body = voice.response_body(sequence, json.dumps(decision))
            voice.reply(handler, body.encode(), close_header=True)
            return
        if provider_control:
            provider_waiting.set()
            while not fixture_stop.is_set() and not control_applied.wait(0.01):
                pass
            if fixture_stop.is_set() or mode == "off-provider":
                return
            body = voice.function_body(sequence, "muted-request", "submit_input",
                                       {"target": "queue", "text": "Inspect the clock label."})
            voice.reply(handler, body.encode(), close_header=True)
            return
        if mode == "context-late-result" and sequence == 2:
            decision = {"input_state": "complete", "speech": "Two plus two is four.",
                        "playback": {"item_id": None, "action": "none"}}
            voice.reply(handler, voice.response_body(sequence, json.dumps(decision)).encode(),
                        close_header=True)
            return
        if work_case:
            if mode in ("stale-source", "unclear-source"):
                if sequence == 1:
                    while not fixture_stop.is_set():
                        events = trace()
                        recognized = [event["through_sample"] for event in events
                                      if event["kind"] == "recognition" and event["current"]]
                        if recognized and any(event["kind"] == "checkpoint" and
                                              event["through_sample"] > recognized[0]
                                              for event in events):
                            break
                        time.sleep(0.01)
                    if fixture_stop.is_set():
                        return
                if sequence == 1 or request.get("tool_choice") != "none":
                    body = voice.function_body(sequence, "stale-clock-request", "submit_input",
                        {"target": "queue", "text": "Read the clock's battery identifier."})
                else:
                    speech = "The background check is complete. Its diagnostic word is violet."
                    playback = {"item_id": None, "action": "none"}
                    input_state = "complete"
                    if mode == "stale-source" and "diagnostic word is violet" not in json.dumps(
                            request.get("input")):
                        speech = None
                    if mode == "unclear-source" and sequence == 2:
                        speech = ("I did not recognize the correction. "
                                  "Please clarify what you want to do.")
                    elif mode == "unclear-source" and not any(
                            event["kind"] == "output_delivered" for event in trace()):
                        overlap_requests.append(sequence)
                        input_state = "open"
                        speech = None
                        playback = {"item_id": "resident-output-2", "action": "keep"}
                    body = voice.response_body(sequence, json.dumps({"input_state": input_state,
                        "speech": speech, "playback": playback}))
                voice.reply(handler, body.encode(), close_header=True)
                return
            if sequence == 1:
                body = voice.function_body(sequence, "resident-clock-request", "submit_input",
                                           {"target": "queue", "text":
                                            "Read the clock's battery identifier from its label."})
            else:
                if mode == "late-result" and sequence == 2:
                    while not fixture_stop.is_set():
                        events = trace()
                        consumed = [event["through_sample"] for event in events
                                    if event["kind"] == "source_consumed"]
                        if consumed and any(event["kind"] == "checkpoint" and
                                            event["through_sample"] > consumed[-1]
                                            for event in events):
                            break
                        time.sleep(0.01)
                    if fixture_stop.is_set():
                        return
                speech = "The clock inspection is complete. It uses a CR2032 battery."
                if mode == "asr-correction":
                    # Public completion can arrive before its correlated reply.
                    # The peer must not invent that reply or speak it twice.
                    facts = []
                    for item in request["input"]:
                        if item.get("type") == "function_call_output":
                            facts.append(json.loads(item["output"]))
                        elif item.get("role") == "developer":
                            for part in item.get("content", []):
                                try:
                                    facts.append(json.loads(part.get("text", "")))
                                except ValueError:
                                    pass
                    terminal = any(isinstance(fact, dict) and
                                   fact.get("kind") == "correlated_working_result" and
                                   fact.get("call_id") == "resident-clock-request" and
                                   fact.get("terminal") for fact in facts)
                    if not terminal or result_reported.is_set():
                        speech = None
                    else:
                        result_reported.set()
                body = voice.response_body(sequence, json.dumps({"input_state": "complete",
                    "speech": speech,
                    "playback": {"item_id": None, "action": "none"}}))
            voice.reply(handler, body.encode(), close_header=True)
            return
        if sequence == 1:
            speech = ("Two plus two is four. The diagnostic answer contains three parts. "
                      "First inspect the label, then read the battery type. Finally check "
                      "the date and keep the original label intact. This is the complete ending.")
            if mode in ("no-diagnostics", "local-secret", "background-completion") or \
                    synthesis_control or capture_playback or cold_echo:
                speech = "Two plus two is four."
            if mode == "working-window" or context_case:
                speech = "The diagnostic word is saffron. " + speech
            playback = {"item_id": None, "action": "none"}
        else:
            speech = None
            playback = {"item_id": "resident-output-1", "action": "resume"}
            if cold_echo and any(event["kind"] == "output_delivered" for event in trace()):
                playback = {"item_id": None, "action": "none"}
        input_state = "complete"
        if (mode == "working-window" or context_case) and sequence > 1:
            speech = (None if mode == "working-window" and request["tool_choice"] == "none"
                      else "The diagnostic word was saffron.")
            playback = {"item_id": None, "action": "none"}
        if mode in ("early-result", "resume-result", "paused-background") and sequence > 1:
            delivered = any(event["kind"] == "output_delivered" for event in trace())
            if delivered:
                speech = "The background check is complete. Its diagnostic word is violet."
                playback = {"item_id": None, "action": "none"}
            elif mode == "early-result" or mode == "paused-background":
                if mode == "early-result" or sequence != 2:
                    overlap_requests.append(sequence)
                input_state = "open"
                speech = None
                playback = {"item_id": "resident-output-1", "action": "keep"}
        decision = {"input_state": input_state, "speech": speech, "playback": playback}
        body = voice.response_body(sequence, json.dumps(decision))
        if mode == "context-estimate" and sequence == 1:
            body = body.replace('"input_tokens":1', '"input_tokens":34000').replace(
                '"total_tokens":2', '"total_tokens":34001')
        voice.reply(handler, body.encode(), close_header=True)

    try:
        working = harness.FakeResponses(credential="resident-working-fixture")
        voice_key = "What" if mode == "local-secret" else "resident-voice-fixture"
        voice = harness.FakeResponses(credential=voice_key)
        voice.AGENTS = dict(voice.AGENTS, **{"voice-fixture": "voice-fixture"})
        working.runtime_handler = working_reply
        voice.runtime_handler = voice_reply
        voice.runtime_count_handler = count_reply
        voice.runtime_compact_handler = compact_reply
        config = configparser.ConfigParser(interpolation=None)
        config["agent"] = {"model": "host-model", "read_agents_md": "false"}
        config["provider working"] = {
            "base_url": f"http://127.0.0.1:{working.port}/v1",
            "api_key": "${SNAG_RESIDENT_WORKING_KEY}", "exact_token_count": "false",
            "native_compaction": "false", "auto_compact_input_tokens": "0",
        }
        config["provider voice"] = {
            "base_url": f"http://127.0.0.1:{voice.port}/v1",
            "api_key": "${SNAG_RESIDENT_VOICE_KEY}", "request_timeout_ms": "30000",
            "exact_token_count": ("auto" if mode == "context-estimate" else
                                  "true" if context_case else "false"),
            "native_compaction": "true" if context_case else "false",
        }
        config["audio"] = {"provider": "voice", "conversation_model": "voice-fixture",
                           "voice_assets": str(assets)}
        config["ui"] = {"typing_pause_ms": "50", "color": "never"}
        with (root / "config.ini").open("w") as output:
            config.write(output)
        environment = dict(os.environ, HOME=str(state), TERM="xterm-256color",
                           SNAG_VOICE_EVAL_OWNER="allow-live",
                           SNAG_VOICE_EVAL_INPUT=str(root / "input.pcm"),
                           SNAG_VOICE_EVAL_OUTPUT=str(root / "rendered.pcm"),
                           SNAG_VOICE_EVAL_UPLINK=str(root / "uplink.pcm"),
                           SNAG_RESIDENT_OUTPUT=str(root),
                           SNAG_RESIDENT_WORKING_KEY="resident-working-fixture",
                           SNAG_RESIDENT_VOICE_KEY=voice_key)
        for name in ("SNAJPAGENT_DOTDIR", "SNAJPAGENT_TEST_OPENAI_BASE",
                     "SNAG_RESIDENT_INPUT_MANIFEST", "SNAG_TEST_RESIDENT_EMPTY_AFTER_COMMIT",
                     "SNAG_TEST_RESIDENT_DELAY_RECOGNITION",
                     "SNAG_TEST_RESIDENT_FINISH_AFTER_INPUT",
                     "SNAG_VOICE_EVAL_CAPTURE_OVERRUN", "SNAG_VOICE_EVAL_CAPTURE_OVERRUN_FILE",
                     "SNAG_VOICE_EVAL_SLOW_CAPTURE",
                     "SNAG_TEST_RESIDENT_COMPACT_AFTER_REPLY",
                     "SNAG_TEST_RESIDENT_EMPTY_AFTER_RECOGNITION", "SNAG_TEST_RESIDENT_DELAY_SYNTHESIS"):
            environment.pop(name, None)
        if mode in ("late-result", "paused-background"):
            environment["SNAG_TEST_RESIDENT_EMPTY_AFTER_COMMIT"] = "1"
        if mode == "asr-correction":
            environment["SNAG_TEST_RESIDENT_DELAY_RECOGNITION"] = "1"
        if mode in ("stale-source", "unclear-source"):
            environment["SNAG_TEST_RESIDENT_EMPTY_AFTER_RECOGNITION"] = "1"
        if mode == "early-result" or synthesis_control:
            environment["SNAG_TEST_RESIDENT_DELAY_SYNTHESIS"] = "1"
        if mode == "no-diagnostics":
            environment.pop("SNAG_RESIDENT_OUTPUT", None)
        environment.pop("SNAG_VOICE_EVAL_ECHO", None)
        if cold_echo:
            environment["SNAG_VOICE_EVAL_BACKEND"] = "1"
            environment["SNAG_VOICE_EVAL_ECHO"] = "1"
        if mode == "capture-overrun":
            environment["SNAG_VOICE_EVAL_CAPTURE_OVERRUN"] = "1"
        if capture_control:
            environment["SNAG_VOICE_EVAL_SLOW_CAPTURE"] = "1"
        if capture_playback:
            environment["SNAG_VOICE_EVAL_SLOW_CAPTURE"] = "after-output"
            environment["SNAG_VOICE_EVAL_BACKEND"] = "1"
        fault_trigger = root / "capture-fault.trigger"
        if capture_fault:
            environment["SNAG_VOICE_EVAL_CAPTURE_OVERRUN_FILE"] = str(fault_trigger)
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
        child = subprocess.Popen([str(driver), "--config", str(root / "config.ini"),
                                  "--dotdir", str(state / "session"), "--provider", "working",
                                  "--no-listen", "--no-client", "Retain a synthetic idle task."],
                                 cwd=root, env=environment, stdin=slave, stdout=slave, stderr=slave)
        children = harness.FixtureChildren(child.pid)
        (root / "processes.json").write_text(json.dumps({
            "fixture_pid": os.getpid(), "cli_pid": child.pid, "state": str(state)}) + "\n")
        os.close(slave)
        slave = -1
        phase = 0
        mute_sent = False
        muted_at = None
        muted_prefix = None
        empty_at = None
        first_delivery_at = None
        progress_sent = 0
        progress_at = 0
        control_sent = None
        control_observed = None
        control_index = None
        read_result_count = 0
        read_result_at = None
        background_wait_at = None
        capture_seen_at = None
        synthesis_seen_at = None
        fault_requested = None
        began = time.monotonic()
        with (root / "terminal.bin").open("wb") as terminal:
            while child.poll() is None:
                if exit_control and control_sent is not None and time.monotonic() - control_sent > 3:
                    raise AssertionError("resident exit did not settle")
                # The completion test also exercises old native CPUs whose
                # local recognition/synthesis is known not to be realtime.
                if time.monotonic() - began > (300 if mode == "background-completion" else 90):
                    raise TimeoutError("resident fixture did not finish")
                if select.select([master], [], [], 0.02)[0]:
                    try:
                        terminal.write(os.read(master, 65536))
                    except OSError:
                        pass
                events = trace()
                if mode == "capture-overrun" and phase == 1:
                    if any(event["kind"] == "capture" for event in events):
                        capture_seen_at = capture_seen_at or time.monotonic()
                    if voice_requests or len(requests) > 1:
                        raise AssertionError("capture loss was ignored before a model request")
                    if any(event["kind"] == "owner_exit" for event in events):
                        os.write(master, b"\x15/exit\r")
                        phase = 3
                        continue
                    if capture_seen_at is not None and time.monotonic() - capture_seen_at > 3:
                        raise AssertionError("voice did not stop after backend capture loss")
                if read_chain:
                    results = [event for event in events if event["kind"] == "host_result" and
                               event["result"].get("call_id", "").startswith("paused-")]
                    if len(results) != read_result_count:
                        read_result_count = len(results)
                        read_result_at = time.monotonic()
                    if read_result_at is not None and time.monotonic() - read_result_at > 3 and \
                            len(voice_requests) < read_result_count + 2:
                        raise AssertionError("paused playback stranded a requested inspection result")
                control_ready = (provider_control and provider_waiting.is_set() or
                                 asr_control and any(event["kind"] == "asr_started" for event in events) or
                                 capture_control and sum(event["kind"] == "capture"
                                                         for event in events) >= 4 or
                                 synthesis_control and any(event["kind"] == "synthesis_started"
                                                           for event in events))
                fault_ready = (provider_waiting.is_set() or mode == "capture-muted-startup" and
                               any(event["kind"] == "capture" for event in events))
                if capture_fault and phase == 1 and fault_ready:
                    if mode in ("capture-muted", "capture-muted-startup") and control_sent is None:
                        os.write(master, b"\x15/voice mute\r")
                        control_sent = time.monotonic()
                    muted = [i for i, event in enumerate(events)
                             if event["kind"] == "capture_gate" and event["muted"]]
                    if mode in ("capture-muted", "capture-muted-startup") and not muted and \
                            time.monotonic() - control_sent > 3:
                        raise AssertionError("mute acknowledgement did not arrive")
                    if (mode == "capture-pending" or muted) and fault_requested is None:
                        fault_trigger.touch(exist_ok=False)
                        fault_requested = time.monotonic()
                    if fault_requested is not None:
                        fields = fault_trigger.read_text().split()
                        if len(fields) == 3:
                            fault_ack = [int(value) for value in fields]
                            if fault_ack[1] != 3 or fault_ack[2] == 0:
                                raise AssertionError("actual backend did not report capture loss")
                            control_applied.set()
                        if any(event["kind"] == "owner_exit" for event in events):
                            os.write(master, b"\x15/exit\r")
                            phase = 3
                            continue
                        if time.monotonic() - fault_requested > 3:
                            raise AssertionError("voice did not stop after observed capture loss")
                if lifecycle_control and not capture_fault and phase == 1 and control_ready:
                    if control_sent is None:
                        if asr_control and any(event["kind"] == "recognition" for event in events):
                            raise AssertionError("recognition finished before control injection")
                        if exit_control:
                            command = b"/exit\r"
                        elif mode.startswith("mute-"):
                            command = b"/voice mute\r"
                        else:
                            command = b"/voice off\r"
                        os.write(master, b"\x15" + command)
                        control_sent = time.monotonic()
                        if exit_control:
                            phase = 3
                            continue
                    if mode.startswith("mute-"):
                        acknowledgements = [i for i, event in enumerate(events)
                                            if event["kind"] == "capture_gate" and event["muted"]]
                    else:
                        acknowledgements = [i for i, event in enumerate(events)
                                            if event["kind"] == "owner_exit"]
                    if acknowledgements:
                        control_index = acknowledgements[-1]
                        if not control_applied.is_set():
                            control_observed = time.monotonic()
                        control_applied.set()
                    elif time.monotonic() - control_sent > 3:
                        raise AssertionError("voice control waited for the pending operation")
                    collected = (mode.startswith("off-") or capture_control or
                                 provider_control and any(event["kind"] == "voice_decision"
                                                          for event in events) or
                                 asr_control and any(event["kind"] == "recognition" for event in events) or
                                 synthesis_control and any(event["kind"] == "output_delivered"
                                                           for event in events))
                    if control_applied.is_set() and collected:
                        if mode.startswith("mute-"):
                            os.write(master, b"\x15/voice off\r")
                        phase = 2
                if mode in ("context-invalid", "context-still-large") and any(
                        event["kind"] == "owner_exit" and event["status"] for event in events):
                    if phase != 3:
                        os.write(master, b"\x15/exit\r")
                        phase = 3
                    continue
                if mode == "working-window" and phase == 1 and progress_sent < 12 and \
                        len(requests) == progress_sent + 1 and time.monotonic() - progress_at > .25 and \
                        any(event["kind"] == "output_started" for event in events):
                    progress_sent += 1
                    progress_at = time.monotonic()
                    os.write(master, f"\x15Synthetic progress {progress_sent}\r".encode())
                if mode == "background-completion" and phase == 1 and not progress_sent and any(
                        event["kind"] == "output_started" for event in events):
                    progress_sent = 1
                    os.write(master, b"\x15Complete the synthetic background check.\r")
                if overlap_requests:
                    raise AssertionError("background assessment overtook pending synthesis")
                if mode == "paused-background" and phase == 1 and not mute_sent and \
                        len(voice_requests) == 2 and any(
                            event["kind"] == "host_result" and event["result"].get("standalone")
                            for event in events):
                    background_wait_at = background_wait_at or time.monotonic()
                    if time.monotonic() - background_wait_at > .5:
                        os.write(master, b"\x15/voice mute\r")
                        mute_sent = True
                delivered = sum(event["kind"] == "output_delivered" for event in events)
                if capture_playback and not delivered and any(
                        event["kind"] == "synthesis_started" for event in events):
                    synthesis_seen_at = synthesis_seen_at or time.monotonic()
                    if time.monotonic() - synthesis_seen_at > len(expected) / 48000 + 2:
                        raise AssertionError("capture drain stranded the running spoken reply")
                if mode == "background-completion" and delivered == 1 and len(requests) == 2:
                    first_delivery_at = first_delivery_at or time.monotonic()
                    if time.monotonic() - first_delivery_at > 3 and len(voice_requests) == 1:
                        raise AssertionError("working completion never woke the voice model")
                if mode == "resume-result" and delivered == 1:
                    first_delivery_at = first_delivery_at or time.monotonic()
                    if time.monotonic() - first_delivery_at > 2 and len(voice_requests) < 3:
                        raise AssertionError("resume silently lost the pending working update")
                if mode in ("stale-source", "unclear-source") and any(
                        event["kind"] == "source_consumed" for event in events):
                    raise AssertionError("background observation promoted superseded recognized source")
                if mode == "unclear-source" and any(event["kind"] == "fixture_empty_asr"
                                                      for event in events):
                    empty_at = empty_at or time.monotonic()
                    if time.monotonic() - empty_at > 2 and len(voice_requests) < 2:
                        raise AssertionError("empty correction stranded the uncommitted input")
                if mode == "late-result" and any(event["kind"] == "fixture_empty_asr"
                                                  for event in events):
                    empty_at = empty_at or time.monotonic()
                    if time.monotonic() - empty_at > 2 and len(voice_requests) < 3:
                        raise AssertionError("interruption silently lost the completed work result")
                if phase == 0 and requests and time.monotonic() - began > 0.8:
                    children.remember()
                    os.write(master, b"\x15/voice on\r")
                    phase = 1
                if mode == "no-diagnostics" and phase == 1 and time.monotonic() - began > 20:
                    os.write(master, b"\x15/exit\r")
                    phase = 3
                if mode == "mute" and not mute_sent and any(
                        event["kind"] == "output_paused" for event in events):
                    os.write(master, b"\x15/voice mute\r")
                    mute_sent = True
                if mode == "mute" and muted_at is None and any(
                        event["kind"] == "capture_gate" and event["muted"] for event in events):
                    muted_at = time.monotonic()
                    muted_prefix = (root / "rendered.pcm").read_bytes()
                if muted_at is not None and time.monotonic() - muted_at > 2:
                    later = (root / "rendered.pcm").read_bytes()[len(muted_prefix):]
                    if not any(later):
                        raise AssertionError("microphone mute left retained output paused")
                    muted_at = None
                    mode = "mute-checked"
                two_outputs = context_case or mode in (
                    "early-result", "resume-result", "unclear-source", "working-window",
                    "paused-background", "background-completion")
                expected_deliveries = 2 if two_outputs else 1
                if phase == 1 and delivered == expected_deliveries:
                    os.write(master, b"\x15/voice off\r")
                    phase = 2
                if phase == 2 and any(event["kind"] == "owner_exit" for event in events):
                    os.write(master, b"\x15/exit\r")
                    phase = 3
                if mode != "capture-overrun" and not capture_fault and any(
                        event["kind"] == "owner_exit" and event["status"] for event in events):
                    raise RuntimeError("resident owner stopped with an error")
            child.wait()
    except BaseException as error:
        failure = f"{type(error).__name__}: {error}"
    finally:
        fixture_stop.set()
        if children is not None:
            children.remember()
        if child and child.poll() is None:
            child.terminate()
            try:
                child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
        for resource in (children, voice, working):
            if resource is not None:
                try:
                    resource.close()
                except Exception as error:
                    failure = (failure or "") + f"; cleanup: {error}"
        for fd in (master, slave):
            if fd >= 0:
                os.close(fd)
    events = trace()
    outputs = list(root.glob("resident-output-*.pcm"))
    rendered = (root / "rendered.pcm").read_bytes() if (root / "rendered.pcm").exists() else b""
    generated = outputs[0].read_bytes() if len(outputs) == 1 else b""
    pauses = [event for event in events if event["kind"] == "output_paused"]
    resumes = [event for event in events if event["kind"] == "output_resumed"]
    exact = retained_stream(rendered, generated, events)
    report = {"failure": failure, "exit_code": child.returncode if child else None,
              "mode": mode,
              "working_requests": len(requests), "voice_requests": len(voice_requests),
              "pauses": pauses, "resumes": resumes, "exact_pcm": exact,
              "generated_frames": len(generated) // 2, "physical_audio": False,
              "external_provider_calls": 0, "state": str(state)}
    journals = store_history.journal_paths(state / "session")
    records = store_history.read_events(journals[0]) if len(journals) == 1 else []
    voice_records = [row["data"] for row in records if row["type"] == "voice_event"]
    user_finals = [row["event"] for row in voice_records
                   if row["event"].get("type") == "voice_transcript" and
                   row["event"].get("speaker") == "user"]
    assistant_ids = [row["event"]["item_id"] for row in voice_records
                     if row["event"].get("type") == "voice_transcript" and
                     row["event"].get("speaker") == "assistant"]
    report["final_user_transcripts"] = user_finals
    reclaims = [event for event in events if event["kind"] == "source_reclaimed"]
    report["source_reclaims"] = reclaims
    report["journal_models"] = sorted({row.get("model") for row in voice_records})
    source_states = []
    if voice_requests:
        for item in voice_requests[-1].get("input", []):
            if item.get("role") != "developer" or not isinstance(item.get("content"), list):
                continue
            for part in item["content"]:
                try:
                    value = json.loads(part.get("text", ""))
                except ValueError:
                    continue
                if isinstance(value, dict) and value.get("kind") == "source_state":
                    source_states.append(value)
    report["source_states"] = source_states
    report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 1 and
                        len(voice_requests) >= (1 if mode == "mute-checked" else 2) and
                        bool(pauses) and len(resumes) == len(pauses) and
                        exact and any(event["kind"] == "output_delivered" and
                                      event["frames"] == len(generated) // 2 for event in events))
    if read_chain:
        results = [event for event in events if event["kind"] == "host_result" and
                   event["result"].get("call_id", "").startswith("paused-")]
        consumed = [event for event in events if event["kind"] == "source_consumed"]
        discarded = [event for event in events if event["kind"] == "output_discarded"]
        replacement = mode == "inspect-replace"
        final_id = "resident-output-4" if replacement else "resident-output-1"
        if replacement:
            first = root / "resident-output-1.pcm"
            second = root / "resident-output-4.pcm"
            exact = len(discarded) == 1 and first.exists() and second.exists()
            if exact:
                cut = discarded[0]["device_delivered_frames"] * 2
                expected = first.read_bytes()[:cut] + second.read_bytes()
                exact = (0 < cut < first.stat().st_size and len(pauses) == 1 and
                         pauses[0]["device_delivered_frames"] * 2 == cut and
                         retained_stream(rendered, expected, pauses))
        report["inspection_results"] = results
        report["source_consumed"] = consumed
        report["discarded"] = discarded
        report["exact_pcm"] = exact
        report["generated_frames"] = sum(path.stat().st_size // 2 for path in outputs)
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 1 and
                            len(voice_requests) == (4 if replacement else 3) and
                            len(results) == (2 if replacement else 1) and len(consumed) == 1 and
                            len(user_finals) == 2 and len(pauses) == 1 and exact and
                            len(resumes) == (0 if replacement else 1) and
                            any(event["kind"] == "output_delivered" and
                                event["item_id"] == final_id for event in events))
    if work_case and mode not in ("stale-source", "unclear-source"):
        terminal = [event for event in events if event["kind"] == "host_result" and
                    event["result"].get("call_id") == "resident-clock-request" and
                    event["result"].get("final") is True]
        consumed = [event for event in events if event["kind"] == "source_consumed"]
        recognized = [event for event in events if event["kind"] == "recognition" and
                      event["current"] and event["status"] == 0 and event["text"].strip()]
        spoken_source = recognized[-1]["text"].strip() if recognized else ""
        final_input = json.dumps(voice_requests[-1].get("input")) if voice_requests else ""
        working_input = json.dumps(requests[-1].get("input")) if requests else ""
        source_prompts = [item.get("content", "") for item in requests[-1].get("input", [])
                          if item.get("role") == "user" and
                          isinstance(item.get("content"), str) and
                          item["content"].startswith("Spoken-source text")] if requests else []
        report["terminal_results"] = terminal
        report["source_consumed"] = consumed
        report["recognized_source"] = spoken_source
        late_empty = (mode != "late-result" or
                      (any(event["kind"] == "recognition" and event["current"] and
                           event["status"] == 0 and event["text"] == "" for event in events) and
                       any(event["kind"] == "voice_decision" and not event["current"]
                           for event in events)))
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 2 and
                            (2 <= len(voice_requests) <= 3 if mode == "asr-correction" else
                             len(voice_requests) == (3 if mode == "late-result" else 2)) and
                            len(terminal) == 1 and len(consumed) == 1 and
                            "CR2032" in final_input and "correlated_working_result" in final_input and
                            "battery" in spoken_source and spoken_source in working_input and
                            len(source_prompts) == 1 and spoken_source in source_prompts[0] and
                            "Read the clock's battery identifier" in source_prompts[0] and
                            consumed[0]["through_sample"] == recognized[-1]["through_sample"] and
                            late_empty and
                            not pauses and exact and any(event["kind"] == "output_delivered"
                                                         for event in events))
        if mode == "asr-correction":
            obsolete = [event for event in events if event["kind"] == "recognition" and
                        not event["current"]]
            report["superseded_recognition"] = obsolete
            report["passed"] = (report["passed"] and result_reported.is_set() and len(obsolete) == 1 and
                                obsolete[0]["status"] == 1 and
                                recognized[-1]["first_sample"] == obsolete[0]["first_sample"] == 0 and
                                recognized[-1]["through_sample"] > obsolete[0]["through_sample"] and
                                "report its battery type" in spoken_source and len(user_finals) == 1)
    if mode == "stale-source":
        consumed = [event for event in events if event["kind"] == "source_consumed"]
        choices = [request.get("tool_choice") for request in voice_requests]
        report["source_consumed"] = consumed
        report["tool_choices"] = choices
        # A final working message may coalesce with voice_output or cause one
        # later silent assessment. Neither may authorize work or repeat PCM.
        report["passed"] = (not failure and report["exit_code"] == 0 and not consumed and
                            not reclaims and
                            not user_finals and
                            len(requests) == 2 and choices[0] == "auto" and
                            2 <= len(choices) <= 4 and all(choice == "none" for choice in choices[1:]) and exact and
                            any(event["kind"] == "fixture_empty_asr" for event in events) and
                            any(event["kind"] == "output_delivered" for event in events))
    if mode in ("early-result", "resume-result", "unclear-source", "working-window",
                "context-budget", "context-estimate", "context-late-result", "paused-background"):
        outputs.sort(key=lambda path: int(path.stem.rsplit("-", 1)[-1]))
        position = 0
        exact = len(outputs) == 2
        for output in outputs:
            pcm = output.read_bytes()
            cuts = [0] + ([event["device_delivered_frames"] * 2 for event in pauses]
                          if output == outputs[0] else []) + [len(pcm)]
            for first, last in zip(cuts, cuts[1:]):
                if first == last:
                    continue
                offset = rendered.find(pcm[first:last], position)
                exact &= offset >= position and not any(rendered[position:offset])
                position = offset + last - first
        exact &= not any(rendered[position:])
        report["exact_pcm"] = exact
        report["generated_frames"] = sum(path.stat().st_size // 2 for path in outputs)
        report["overlap_requests"] = overlap_requests
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 2 and
                            len(voice_requests) in ((2, 3) if mode == "early-result" else (3, 4)) and
                            not overlap_requests and exact)
        if mode == "working-window":
            items = voice_requests[-1].get("input", []) if voice_requests else []
            snapshots = []
            for item in items:
                for part in item.get("content", []) if isinstance(item.get("content"), list) else []:
                    try:
                        value = json.loads(part.get("text", ""))
                    except ValueError:
                        continue
                    if isinstance(value, dict) and value.get("kind") == "working_context_snapshot":
                        snapshots.append(value)
            encoded = json.dumps(items)
            report["request_input_bytes"] = len(encoded.encode())
            report["working_snapshots"] = snapshots
            report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 13 and
                                len(voice_requests) == 3 and exact and len(snapshots) == 1 and
                                len(user_finals) == 2 and
                                "diagnostic word" in user_finals[-1]["text"].lower() and
                                [request["tool_choice"] for request in voice_requests] ==
                                ["auto", "none", "auto"] and
                                len(json.dumps(snapshots).encode()) < 12000 and
                                "Synthetic progress marker 12." in json.dumps(snapshots) and
                                "response_output" not in encoded and
                                sum("saffron" in json.dumps(item) for item in items
                                    if item.get("role") == "assistant") == 1)
        if mode == "unclear-source":
            consumed = [event for event in events if event["kind"] == "source_consumed"]
            report["source_consumed"] = consumed
            report["tool_choices"] = [request.get("tool_choice") for request in voice_requests]
            report["passed"] = (report["passed"] and not consumed and not user_finals and
                                report["tool_choices"] == ["auto", "none", "none"] and
                                any(event["kind"] == "fixture_empty_asr" for event in events))
    report["passed"] = report["passed"] and report["journal_models"] == ["voice-fixture"]
    if mode == "background-completion":
        position = 0
        exact_outputs = bool(outputs)
        for path in sorted(outputs):
            pcm = path.read_bytes()
            offset = rendered.find(pcm, position)
            exact_outputs = exact_outputs and bool(pcm) and offset >= position and not any(rendered[position:offset])
            if offset >= position:
                position = offset + len(pcm)
        report["exact_pcm"] = exact_outputs and not any(rendered[position:])
        report["generated_frames"] = sum(path.stat().st_size // 2 for path in outputs)
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 2 and
                            len(voice_requests) == 2 and len(user_finals) == 1 and
                            not pauses and not overlap_requests and report["exact_pcm"] and
                            sum(event["kind"] == "output_delivered" for event in events) == 2 and
                            report["journal_models"] == ["voice-fixture"])
    if mode == "local-secret":
        recognized = [event for event in events if event["kind"] == "recognition"]
        evidence = json.dumps([events, voice_requests, records])
        report["secret_filter_passed"] = voice_key not in evidence
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 1 and
                            len(voice_requests) == 1 and len(user_finals) == 1 and
                            len(recognized) == 1 and "<redacted:secret>" in recognized[0]["text"] and
                            "plus" in recognized[0]["text"] and report["secret_filter_passed"] and
                            exact and bool(generated) and not pauses and
                            any(event["kind"] == "output_delivered" and
                                event["frames"] == len(generated) // 2 for event in events) and
                            report["journal_models"] == ["voice-fixture"])
    if mode == "capture-overrun":
        stopped = [row["event"] for row in voice_records
                   if row["event"].get("type") == "voice_stopped"]
        report["voice_stopped"] = stopped
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 1 and
                            not voice_requests and not user_finals and not outputs and
                            any(event["kind"] == "capture" for event in events) and
                            any(event["kind"] == "owner_exit" and event["status"] and
                                event["error"] == "Audio capture lost data; voice stopped"
                                for event in events) and
                            any(row.get("reason") == "Audio capture lost data; voice stopped"
                                for row in stopped) and
                            not any(event["kind"] == "source_consumed" for event in events))
    if mode == "no-diagnostics":
        stopped = [row["event"] for row in voice_records
                   if row["event"].get("type") == "voice_stopped"]
        report["voice_stopped"] = stopped
        report["expected_frames"] = len(expected) // 2
        report["exact_pcm"] = retained_stream(rendered, expected, [])
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 1 and
                            len(voice_requests) == 1 and len(user_finals) == 1 and
                            report["exact_pcm"] and len(stopped) == 1 and
                            stopped[0].get("reason") == "Voice stopped." and
                            not trace_path.exists() and not outputs and
                            not (root / "resident-input-16k.pcm").exists() and
                            report["journal_models"] == ["voice-fixture"])
    if cold_echo:
        microphone = array.array("h")
        near = array.array("h")
        playback = array.array("h")
        microphone.frombytes((root / "rendered.pcm.microphone").read_bytes())
        near.frombytes((root / "rendered.pcm.near").read_bytes())
        playback.frombytes(rendered)
        if sys.byteorder != "little":
            for samples in (microphone, near, playback):
                samples.byteswap()
        equation = len(microphone) == len(near) == len(playback)
        for at, (observed, user) in enumerate(zip(microphone, near)):
            reference = playback[at - 1440] if at >= 1440 else 0
            echo = reference // 2 if reference >= 0 else -((-reference) // 2)
            equation = equation and observed == min(32767, max(-32768, user + echo))
        stopped = [row["event"] for row in voice_records
                   if row["event"].get("type") == "voice_stopped"]
        report["feedback_equation_exact"] = equation
        report["exact_pcm"] = retained_stream(rendered, expected, [])
        report["expected_frames"] = len(expected) // 2
        report["passed"] = (not failure and report["exit_code"] == 0 and equation and
            len(requests) == 1 and len(voice_requests) == 1 and len(user_finals) == 1 and
            not pauses and report["exact_pcm"] and len(stopped) == 1 and
            stopped[0].get("reason") == "Voice stopped." and
            report["journal_models"] == ["voice-fixture"])
    if capture_playback:
        captures = [event for event in events if event["kind"] == "capture"]
        intervals = [b["time_ms"] - a["time_ms"]
                     for a, b in zip(captures[-4:], captures[-3:])]
        report["late_capture_intervals_ms"] = intervals
        report["expected_frames"] = len(expected) // 2
        report["exact_pcm"] = retained_stream(rendered, expected, [])
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 1 and
                            len(voice_requests) == 1 and len(user_finals) == 1 and
                            len(intervals) == 3 and min(intervals) >= 25 and
                            generated == expected and report["exact_pcm"] and not pauses and
                            any(event["kind"] == "synthesized" and
                                event["frames"] == len(expected) // 2 for event in events) and
                            any(event["kind"] == "output_delivered" and
                                event["frames"] == len(expected) // 2 for event in events) and
                            any(event["kind"] == "owner_exit" and event["status"] == 0
                                for event in events) and
                            report["journal_models"] == ["voice-fixture"])
    if mode in ("late-result", "stale-source", "unclear-source"):
        report["passed"] = (report["passed"] and len(source_states) == 1 and
                            source_states[0]["recognized_source_current"] is False and
                            source_states[0]["capture_revision"] >
                            source_states[0]["recognized_revision"])
    report["assistant_transcript_ids"] = assistant_ids
    if lifecycle_control and not capture_fault:
        if exit_control:
            control_index = next((i for i, event in enumerate(events)
                                  if event["kind"] == "owner_exit"), None)
            if control_index is not None:
                control_applied.set()
        stopped = [event for event in events if event["kind"] == "owner_exit"]
        public_stops = [row["event"] for row in voice_records
                        if row["event"].get("type") == "voice_stopped"]
        report["voice_stopped"] = public_stops
        decisions = [event for event in events if event["kind"] == "voice_decision"]
        captures_after = [event for event in events[(control_index or 0) + 1:]
                          if event["kind"] == "capture"]
        report["control_acknowledged"] = control_applied.is_set()
        report["control_observed_ms"] = (round(1000 * (control_observed - control_sent), 1)
                                         if control_observed is not None else None)
        report["captures_after_control"] = len(captures_after)
        report["decisions"] = decisions
        report["passed"] = (not failure and report["exit_code"] == 0 and
                            control_applied.is_set() and not captures_after and
                            len(requests) == 1 and
                            len(voice_requests) == (0 if asr_control or capture_control else 1) and
                            len(stopped) == 1 and stopped[0]["status"] == 0 and
                            len(public_stops) == 1 and
                            (synthesis_control or not assistant_ids and not user_finals) and
                            (mode == "mute-synthesis" or not any(rendered)) and
                            not any(event["kind"] == "source_consumed" for event in events) and
                            report["journal_models"] == ["voice-fixture"])
        if capture_control:
            captures = [event for event in events if event["kind"] == "capture"]
            intervals = [b["time_ms"] - a["time_ms"] for a, b in zip(captures[:3], captures[1:4])]
            report["initial_capture_intervals_ms"] = intervals
            # Require the evaluator's 30 ms consumer delay, not an ordinary fast drain.
            report["passed"] = (report["passed"] and len(intervals) == 3 and min(intervals) >= 25 and
                                not any(event["kind"] == "asr_started" for event in events))
        if mode == "mute-provider":
            report["passed"] = (report["passed"] and len(decisions) == 1 and
                                decisions[0]["status"] == 1 and not decisions[0]["current"])
        if mode == "mute-asr":
            recognitions = [event for event in events if event["kind"] == "recognition"]
            report["passed"] = (report["passed"] and len(recognitions) == 1 and
                                recognitions[0]["status"] == 1 and not recognitions[0]["current"])
        if mode == "mute-synthesis":
            report["passed"] = (report["passed"] and report["exact_pcm"] and
                                any(event["kind"] == "output_delivered" for event in events))
    if context_case:
        report["count_requests"] = len(count_requests)
        report["compact_requests"] = len(compact_requests)
        source = compact_requests[0].get("input", []) if compact_requests else []
        preserved = ("saffron" in json.dumps(source) and
                     "What was the diagnostic word?" not in json.dumps(source))
        final_input = voice_requests[-1].get("input", []) if voice_requests else []
        if mode == "context-late-result":
            encoded = json.dumps(final_input)
            results = [event for event in events if event["kind"] == "host_result" and
                       event["result"].get("call_id") == "resident-clock-request" and
                       event["result"].get("final") is True]
            report["terminal_results"] = results
            report["passed"] = (not failure and report["exit_code"] == 0 and
                                len(requests) == 2 and len(voice_requests) == 3 and
                                len(count_requests) == 4 and len(compact_requests) == 1 and
                                len(results) == 1 and report["exact_pcm"] and
                                bool(reclaims) and reclaims[0]["reason"] == "owner_receipt" and
                                reclaims[0]["first_sample"] == consumed[0]["through_sample"] and
                                "resident-clock-request" in json.dumps(source) and
                                "Two plus two is four." in encoded and
                                "correlated_working_result" in encoded and "CR2032" in encoded)
        elif mode in ("context-budget", "context-estimate"):
            users = [item for item in final_input if item.get("role") == "user"]
            report["passed"] = (not failure and report["exit_code"] == 0 and
                                len(voice_requests) == 2 and len(compact_requests) == 1 and
                                len(count_requests) == (1 if mode == "context-estimate" else 3) and
                                preserved and len(users) == 1 and
                                "What was the diagnostic word?" in json.dumps(users) and
                                final_input[0].get("type") == "compaction" and
                                report["exact_pcm"] and
                                sum(event["kind"] == "output_delivered" for event in events) == 2)
        else:
            report["passed"] = (not failure and report["exit_code"] == 0 and
                                len(voice_requests) == 1 and len(compact_requests) == 1 and
                                preserved and len(user_finals) == 1 and report["exact_pcm"] and
                                any(event["kind"] == "owner_exit" and event["status"]
                                    for event in events))
    if capture_fault:
        stopped = [row["event"] for row in voice_records
                   if row["event"].get("type") == "voice_stopped"]
        exits = [event for event in events if event["kind"] == "owner_exit"]
        report["voice_stopped"] = stopped
        report["owner_exits"] = exits
        report["fault_ack"] = fault_ack
        report["fault_stop_ms"] = (exits[0]["time_ms"] - fault_ack[0]
                                   if exits and fault_ack else None)
        report["passed"] = (not failure and report["exit_code"] == 0 and len(requests) == 1 and
                            len(voice_requests) == (0 if mode == "capture-muted-startup" else 1) and
                            not user_finals and not outputs and fault_ack is not None and fault_ack[1] == 3 and fault_ack[2] != 0 and
                            any(event["status"] and event["error"] ==
                                "Audio capture lost data; voice stopped" for event in exits) and
                            any(row.get("reason") == "Audio capture lost data; voice stopped"
                                for row in stopped) and
                            not any(event["kind"] == "source_consumed" for event in events))
        if mode in ("capture-muted", "capture-muted-startup"):
            gates = [i for i, event in enumerate(events)
                     if event["kind"] == "capture_gate" and event["muted"]]
            report["mute_ack_ms"] = events[gates[-1]]["time_ms"] if gates else None
            report["passed"] = (report["passed"] and bool(gates) and
                                fault_ack[0] >= report["mute_ack_ms"] and not any(
                                    event["kind"] == "capture"
                                    for event in events[gates[-1] + 1:]))
        if mode != "capture-muted-startup":
            report["passed"] = (report["passed"] and
                                voice_requests[0]["tool_choice"] == "auto")
    report["passed"] = report["passed"] and len(assistant_ids) == len(set(assistant_ids))
    (root / "journal.json").write_text(json.dumps(records, indent=2) + "\n")
    (root / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    retained = {"voice": voice_requests, "working": requests, "counts": count_requests,
                "compactions": compact_requests}
    (root / "requests.json").write_text(json.dumps(retained, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    print("Resident owner evidence:", root)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    if len(sys.argv) not in (4, 5) or (len(sys.argv) == 5 and
                                    sys.argv[4] not in ("capture-pending", "capture-muted",
                                                       "capture-muted-startup", "mute", "work",
                                                       "late-result", "stale-source",
                                                       "asr-correction", "capture-overrun",
                                                       "early-result", "resume-result", "unclear-source",
                                                       "no-diagnostics", "local-secret", "working-window",
                                                       "background-completion",
                                                       "mute-provider", "off-provider",
                                                       "mute-asr", "off-asr",
                                                       "mute-capture", "off-capture", "exit-capture",
                                                       "playback-capture", "cold-echo",
                                                       "inspect-resume", "inspect-replace",
                                                       "paused-background",
                                                       "mute-synthesis", "off-synthesis",
                                                       "context-budget",
                                                       "context-invalid", "context-still-large",
                                                       "context-estimate", "context-late-result")):
        raise SystemExit("usage: test_resident_voice.py DRIVER SYNTHESIZER ASSET_DIRECTORY "
                         "[capture-pending|capture-muted|capture-muted-startup|"
                         "mute|work|asr-correction|late-result|stale-source|early-result|resume-result|unclear-source|"
                         "no-diagnostics|local-secret|working-window|background-completion|mute-provider|off-provider|"
                         "mute-asr|off-asr|mute-synthesis|off-synthesis|"
                         "mute-capture|off-capture|exit-capture|playback-capture|cold-echo|"
                         "inspect-resume|inspect-replace|paused-background|"
                         "context-budget|context-invalid|"
                         "context-still-large|"
                         "context-estimate|context-late-result]")
    def stop(signum, frame):
        raise KeyboardInterrupt("owned resident fixture stopped")
    signal.signal(signal.SIGTERM, stop)
    raise SystemExit(run(*(Path(value).resolve() for value in sys.argv[1:4]),
                         sys.argv[4] if len(sys.argv) == 5 else "resume"))
