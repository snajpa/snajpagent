#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Provider recognition through the normal owner, real DSP and a local HTTP peer."""

import array
import configparser
from email.parser import BytesParser
from email.policy import default
import fcntl
import io
import json
import os
from pathlib import Path
import pty
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import wave

import store_history
import tmux_terminal as harness
from test_resident_voice import retained_stream


def run(driver, synthesizer, assets, mode):
    local_quiet = mode in ("local-quiet-pending", "local-quiet-correction", "local-open-continuation",
                          "local-work-continuation")
    local_work = mode == "local-work-continuation"
    local_correction = mode == "local-quiet-correction"
    local_open = mode == "local-open-continuation"
    requested_mode = mode
    recording = mode.startswith("debug-recording-")
    if recording:
        mode = mode.removeprefix("debug-recording-")
    if local_quiet:
        mode = "quiet-pending"
    quiet_handoff = mode in ("quiet-work", "quiet-rejected", "quiet-work-resume", "quiet-read-resume")
    quiet_read = mode == "quiet-read-resume"
    quiet_resume = mode in ("quiet-work-resume", "quiet-read-resume")
    quiet_rejected = mode == "quiet-rejected"
    quiet_case = quiet_handoff or mode in ("quiet", "quiet-echo", "quiet-pending")
    quiet_pending = mode == "quiet-pending"
    quiet_question = ("Please inspect the clock label." if quiet_handoff and not quiet_read
                      else "What is the status?")
    if local_correction:
        quiet_question = "Actually, what is three plus three?"
    if local_work:
        quiet_question = "And report the battery type."
    split = mode.startswith("split-")
    split_stored = mode == "split-stored"
    split_missing = mode == "split-missing"
    selected_mode = requested_mode
    if split:
        mode = mode[len("split-"):]
    if split_stored:
        mode = "secret"
    if split_missing:
        mode = "unavailable"
    unavailable_reason = (b"use /configure after correcting the login" if split_missing else
                          b"Provider transcription requires linked media encoding")
    receipt_empty = mode == "receipt-empty"
    receipt_current = mode == "receipt-current"
    receipt_case = receipt_empty or receipt_current
    background_rejection = mode == "background-rejection"
    finished_boundary = mode == "finished-boundary"
    decision_correction = mode == "decision-correction"
    count_correction = mode == "count-correction"
    compact_activity = mode == "compact-activity"
    result_activity = mode in ("result-activity", "compact-activity")
    result_decisions = 2 if compact_activity else 3
    request_correction = decision_correction or count_correction
    held_request = request_correction or result_activity
    root = Path(tempfile.mkdtemp(prefix="resident-transcription.", dir="build")).resolve()
    root.chmod(0o700)
    state = Path(tempfile.mkdtemp(prefix="sjrt.", dir=Path("/tmp").resolve()))
    shutil.copy2(Path(__file__).with_name("test_store"), root / "history-reader")
    shutil.copy2(Path(__file__).with_name("test_audio_flac"), root / "audio-reader")
    store_history.READER = root / "history-reader"
    subprocess.run([str(synthesizer), str(assets / "speech/config.json"),
                    str(assets / "speech/alba.safetensors"), str(root), "fixture",
                    "Inspect the label." if local_work else "What is two plus two?"],
                   check=True, timeout=120)
    question = (root / "fixture.pcm").read_bytes()
    idle = 400 if mode == "long-idle" else 35 if mode == "idle" else 5 if background_rejection else 0
    pcm = bytearray((60 if result_activity else 45 if finished_boundary else idle + 25) * 24000 * 2)
    pcm[idle * 48000:idle * 48000 + len(question)] = question
    if quiet_case:
        (root / "quiet").mkdir()
        subprocess.run([str(synthesizer), str(assets / "speech/config.json"),
                        str(assets / "speech/alba.safetensors"), str(root / "quiet"),
                        "fixture", quiet_question], check=True, timeout=120)
        quiet = array.array("h")
        quiet.frombytes((root / "quiet/fixture.pcm").read_bytes())
        if sys.byteorder != "little":
            quiet.byteswap()
        # A fixed low-level test signal exposes history-dependent detection.
        # This scaling belongs only to the fixture, never to the capture path.
        quiet = array.array("h", (int(sample / 128) for sample in quiet))
        if sys.byteorder != "little":
            quiet.byteswap()
        quiet = quiet.tobytes()
        assert 0 < len(quiet) < 4 * 48000
        pcm[312000:312000 + len(quiet)] = quiet
    if mode == "correction" or receipt_case:
        pcm[6 * 48000:6 * 48000 + len(question)] = question
    if request_correction:
        (root / "correction").mkdir()
        subprocess.run([str(synthesizer), str(assets / "speech/config.json"),
                        str(assets / "speech/alba.safetensors"), str(root / "correction"),
                        "fixture", "Actually, what is three plus three?"], check=True, timeout=120)
        correction = (root / "correction/fixture.pcm").read_bytes()
        pcm[6 * 48000:6 * 48000 + len(correction)] = correction
    (root / "input.pcm").write_bytes(pcm)
    stop = threading.Event()
    pending = threading.Event()
    release = threading.Event()
    decision_waiting = threading.Event()
    decision_closed = threading.Event()
    terminal_assessed = threading.Event()
    uploads, requests, decisions, counts, compacts, formats, encoded_sizes = [], [], [], [], [], [], []
    working = voice = transcription = child = children = None
    transcription_requests = []
    master = slave = -1
    failure = None
    unavailable_output = bytearray()
    trace_path = root / "resident-events.jsonl"

    def trace():
        if not trace_path.exists():
            return []
        return [json.loads(line) for line in trace_path.read_text().splitlines(keepends=True)
                if line.endswith("\n")]

    def working_reply(handler, request, sequence):
        requests.append(request)
        if receipt_case and sequence == 2:
            while not stop.is_set() and not release.wait(.01):
                pass
            if stop.is_set():
                return
        if background_rejection and sequence == 1:
            while not stop.is_set() and not any(event["kind"] == "capture" for event in trace()):
                time.sleep(.01)
            if stop.is_set():
                return
        if result_activity and sequence == 1:
            while not stop.is_set() and not any(event["kind"] == "output_delivered"
                                                for event in trace()):
                time.sleep(.01)
            if stop.is_set():
                return
            body = working.function_body(sequence, "background-result", "voice_output",
                                         {"text": "The background result is saffron."})
            working.reply(handler, body.encode(), close_header=True)
            return
        text = "The check is complete." if sequence > 1 else "Synthetic work is idle."
        working.reply(handler, working.response_body(sequence, text).encode(), close_header=True)

    def hold_request(handler):
        decision_waiting.set()
        while not stop.is_set():
            try:
                if select.select([handler.connection], [], [], .01)[0] and \
                        handler.connection.recv(1, socket.MSG_PEEK) == b"":
                    decision_closed.set()
                    handler.close_connection = True
                    return
            except ConnectionResetError:
                decision_closed.set()
                handler.close_connection = True
                return

    def count_reply(handler, request):
        counts.append(request)
        if count_correction and len(counts) == 1:
            hold_request(handler)
            return
        tokens = 34000 if compact_activity and len(counts) == 2 else 1000
        body = json.dumps({"object": "response.input_tokens", "input_tokens": tokens}).encode()
        voice.reply(handler, body, "application/json", close_header=True)

    def compact_reply(handler, request):
        compacts.append(request)
        assert "The background result is saffron." in json.dumps(request["input"])
        hold_request(handler)

    def voice_reply(handler, request, sequence):
        decisions.append(request)
        if background_rejection and sequence == 1:
            assert request["tool_choice"] == "none"
            assert all(item.get("role") == "developer" for item in request["input"])
            body = json.dumps({"error": {"type": "invalid_request_error",
                                         "code": "missing_required_parameter",
                                         "message": "Input required."}}).encode()
            handler.send_response(400)
            handler.send_header("Content-Type", "application/json")
            handler.send_header("Content-Length", str(len(body)))
            handler.send_header("Connection", "close")
            handler.end_headers()
            handler.wfile.write(body)
            handler.close_connection = True
            return
        if background_rejection:
            assert sequence == 2 and request["tool_choice"] == "auto"
            assert any(item.get("role") == "user" for item in request["input"])
            assert "Synthetic work is idle." in json.dumps(request["input"])
        if quiet_case:
            assert sequence <= (4 if local_work or quiet_resume and not quiet_read else
                                3 if quiet_handoff else 2)
            if quiet_pending and sequence == 1:
                if local_open or local_work:
                    body = voice.response_body(sequence, json.dumps({
                        "input_state": "open", "speech": None,
                        "playback": {"item_id": None, "action": "none"}}))
                    voice.reply(handler, body.encode(), close_header=True)
                else:
                    hold_request(handler)
                return
            if quiet_handoff and sequence == 2:
                assert quiet_question in json.dumps(request["input"])
                assert request["tool_choice"] == "auto"
                tool = "inspect_session" if quiet_read else "submit_input"
                arguments = {} if quiet_read else {
                    "target": "1" * 32 if quiet_rejected else "queue", "text": quiet_question}
                body = voice.function_body(sequence, "quiet-work", tool, arguments)
                voice.reply(handler, body.encode(), close_header=True)
                return
            playback = {"item_id": None, "action": "none"}
            speech = ("Two plus two is four. The diagnostic answer contains three parts. "
                      "First inspect the label, then read the battery type. Finally check "
                      "the date and keep the original label intact. This is the complete ending.")
            if local_work and sequence >= 2:
                current_input = next(item["content"] for item in reversed(request["input"])
                                     if item.get("role") == "user")
                source_text = json.dumps(current_input).lower()
                assert "inspect" in source_text and "label" in source_text and "battery" in source_text
                if sequence == 2:
                    body = voice.function_body(sequence, "local-window-work", "submit_input",
                                               {"target": "queue", "text":
                                                "Inspect the label and report the battery type."})
                else:
                    terminal = False
                    for item in request["input"]:
                        parts = ([item["output"]] if item.get("type") == "function_call_output" else
                                 [part.get("text", "") for part in item.get("content", [])]
                                 if item.get("role") == "developer" else [])
                        for part in parts:
                            try:
                                fact = json.loads(part)
                            except ValueError:
                                continue
                            terminal = terminal or (isinstance(fact, dict) and
                                fact.get("kind") == "correlated_working_result" and
                                fact.get("call_id") == "local-window-work" and fact.get("terminal"))
                    speech = None
                    if terminal:
                        assert not terminal_assessed.is_set()
                        terminal_assessed.set()
                        speech = "The check is complete."
                    body = voice.response_body(sequence, json.dumps({"input_state": "complete",
                        "speech": speech, "playback": {"item_id": None, "action": "none"}}))
                voice.reply(handler, body.encode(), close_header=True)
                return
            if sequence > 1:
                if local_quiet:
                    current_input = next(item["content"] for item in reversed(request["input"])
                                         if item.get("role") == "user")
                    current_text = json.dumps(current_input).lower()
                    wanted = "actually" if local_correction else "status"
                    assert wanted in current_text, \
                        "local recognition lost the quiet continuation"
                else:
                    assert quiet_question in json.dumps(request["input"])
                speech = ("I could not submit that request." if quiet_rejected else
                          "The check is complete." if quiet_handoff else
                          "The working agent is idle. No inspection has run.")
                if local_correction:
                    speech = "Three plus three is six."
                if quiet_handoff:
                    assert request["tool_choice"] == ("auto" if quiet_read else "none"), \
                        "reply changed input action authority"
                    facts = []
                    for item in request["input"]:
                        if item.get("type") == "function_call_output":
                            facts.append(json.loads(item["output"]))
                        if item.get("role") == "developer":
                            for part in item.get("content", []):
                                try:
                                    facts.append(json.loads(part.get("text", "")))
                                except ValueError:
                                    pass
                    assert any(isinstance(fact, dict) and
                               fact.get("kind") == "correlated_working_result" and
                               fact.get("call_id") == "quiet-work" and fact.get("terminal")
                               for fact in facts), "background update is not a correlated reply"
                    if sequence == 3:
                        assert not terminal_assessed.is_set()
                        terminal_assessed.set()
                    if not quiet_rejected and not quiet_read:
                        assert "The check is complete." in json.dumps(request["input"])
                    if quiet_resume and sequence == 3:
                        speech = None
                for item in request["input"]:
                    if item.get("role") != "developer":
                        continue
                    for part in item.get("content", []):
                        try:
                            value = json.loads(part.get("text", ""))
                        except ValueError:
                            continue
                        if isinstance(value, dict) and value.get("kind") == "playback_state":
                            assert value["paused"]
                            assert not quiet_resume or sequence == 3
                            playback = {"item_id": value["item_id"],
                                        "action": "resume" if quiet_resume else "discard"}
                if quiet_handoff and sequence == 3:
                    assert playback["item_id"], "paused answer disappeared before its disposition"
            body = voice.response_body(sequence, json.dumps({
                "input_state": "complete", "speech": speech, "playback": playback}))
            voice.reply(handler, body.encode(), close_header=True)
            return
        if decision_correction and sequence == 1 or mode == "result-activity" and sequence == 2:
            hold_request(handler)
            return
        if (mode == "work" or receipt_case) and sequence == 1:
            body = voice.function_body(sequence, "transcribed-work", "submit_input",
                                       {"target": "queue", "text": "Inspect the clock label."})
        elif receipt_case:
            tools = "auto" if receipt_current and sequence == 2 else "none"
            assert request["tool_choice"] == tools
            assert 2 <= sequence <= 4
            terminal = False
            for item in request["input"]:
                if item.get("role") != "developer":
                    continue
                for part in item.get("content", []):
                    if not isinstance(part, dict):
                        continue
                    try:
                        fact = json.loads(part.get("text", ""))
                    except ValueError:
                        continue
                    if isinstance(fact, dict) and fact.get("kind") == "correlated_working_result":
                        assert fact["call_id"] == "transcribed-work" and fact["terminal"] is True
                        terminal = True
            if terminal:
                assert "The check is complete." in json.dumps(request["input"])
                assert not terminal_assessed.is_set()
                terminal_assessed.set()
            speech = "The check is complete." if terminal else None
            if sequence == 2:
                speech = None if receipt_empty else "Two plus two is four."
            body = voice.response_body(sequence, json.dumps({
                "input_state": "complete", "speech": speech,
                "playback": {"item_id": None, "action": "none"}}))
        else:
            speech = "Three plus three is six." if request_correction else "Two plus two is four."
            if result_activity and sequence >= result_decisions:
                assert "The background result is saffron." in json.dumps(request["input"])
                speech = "The background result is saffron."
            body = voice.response_body(sequence, json.dumps({
                "input_state": "complete", "speech": speech,
                "playback": {"item_id": None, "action": "none"}}))
        voice.reply(handler, body.encode(), close_header=True)
        if receipt_case and sequence == 2:
            release.set()

    try:
        working = harness.FakeResponses(credential="transcription-working-key")
        voice = harness.FakeResponses(credential="transcription-voice-key")
        if split:
            transcription = harness.FakeResponses(credential="isolated-recognition-fixture")
        voice.AGENTS = dict(voice.AGENTS, **{"voice-fixture": "voice-fixture"})
        working.runtime_handler = working_reply
        voice.runtime_handler = voice_reply
        if count_correction or compact_activity:
            voice.runtime_count_handler = count_reply
        if compact_activity:
            voice.runtime_compact_handler = compact_reply
        normal_handle = voice.handle

        def transcribe(handler):
            if not split and handler.path != "/v1/audio/transcriptions":
                return normal_handle(handler)
            try:
                assert handler.path == "/v1/audio/transcriptions"
                peer = transcription if split else voice
                assert handler.headers["Authorization"] == "Bearer " + peer.credential
                if split_stored:
                    assert not handler.headers.get("ChatGPT-Account-Id")
                transcription_requests.append(handler.path)
                raw = handler.rfile.read(int(handler.headers["Content-Length"]))
                message = BytesParser(policy=default).parsebytes(
                    b"Content-Type: " + handler.headers["Content-Type"].encode() +
                    b"\r\nMIME-Version: 1.0\r\n\r\n" + raw)
                parts = {part.get_param("name", header="content-disposition"):
                         part.get_payload(decode=True) for part in message.iter_parts()}
                assert set(parts) == {"file", "model", "response_format"}
                assert parts["model"] == b"fixture-transcriber"
                assert parts["response_format"] == b"json"
                encoded = parts["file"]
                assert len(encoded) <= 12 * 1024 * 1024
                format = "flac" if encoded.startswith(b"fLaC") else "wav"
                file_part = next(part for part in message.iter_parts()
                                 if part.get_param("name", header="content-disposition") == "file")
                assert file_part.get_filename() == "segment." + format
                assert file_part.get_content_type() == "audio/" + format
                path = root / f"upload-{len(uploads) + 1}.{format}"
                path.write_bytes(encoded)
                formats.append(format)
                encoded_sizes.append(len(encoded))
                if format == "flac":
                    samples = subprocess.check_output([
                        str(root / "audio-reader"),
                        "decode", str(path)], timeout=30)
                else:
                    with wave.open(io.BytesIO(encoded), "rb") as wav:
                        assert (wav.getnchannels(), wav.getsampwidth(), wav.getframerate()) == (1, 2, 16000)
                        samples = wav.readframes(wav.getnframes())
                uploads.append(samples)
                pending.set()
                if mode in ("mute", "off"):
                    while not stop.is_set() and not release.wait(.01):
                        pass
                if mode == "correction" and len(uploads) == 1:
                    while not stop.is_set() and not any(
                            event["kind"] == "recognition" and event["status"] == 1 for event in trace()):
                        time.sleep(.01)
                if stop.is_set():
                    return
                text = "What is two plus two?"
                if quiet_case:
                    assert len(uploads) <= 2
                    if len(uploads) == 2:
                        text = ("What is two plus two? What is the status?" if quiet_pending
                                else quiet_question)
                elif receipt_case:
                    assert len(uploads) <= 3
                    text = ("Please inspect the clock label." if len(uploads) < 3 else
                            "" if receipt_empty else "What is two plus two?")
                elif mode == "work":
                    text = "Please inspect the clock label."
                elif mode == "correction":
                    text = "Old request." if len(uploads) == 1 else "New corrected request."
                elif request_correction and len(uploads) == 2:
                    text = "What is two plus two? Actually, what is three plus three?"
                elif result_activity and len(uploads) == 2:
                    text = ""
                elif mode == "empty":
                    text = ""
                elif mode == "secret":
                    text = "The fixture secret is " + peer.credential
                body = json.dumps({"text": text, "asset_pointer": "untrusted-private-pointer",
                                   "asset_ttl": "30d"}).encode()
                status = 200
                if mode == "error":
                    status, body = 503, b'{"error":"fixture transient failure"}'
                elif mode == "invalid":
                    body = b'{"text":17}'
                elif mode == "nul":
                    body = b'{"text":"valid\\u0000hidden"}'
                voice.reply(handler, body, "application/json", status, close_header=True)
            except (BrokenPipeError, ConnectionResetError):
                if mode not in ("mute", "off", "correction"):
                    raise
            except BaseException as error:
                voice.failure = error
                handler.close_connection = True

        if split:
            transcription.handle = transcribe
        else:
            voice.handle = transcribe
        config = configparser.ConfigParser(interpolation=None)
        config["agent"] = {"model": "host-model", "read_agents_md": "false", "retry_auto": "false"}
        for name, peer in (("working", working), ("voice", voice)):
            config["provider " + name] = {
                "base_url": f"http://127.0.0.1:{peer.port}/v1",
                "api_key": "${SNAG_TRANSCRIPTION_" + name.upper() + "}",
                "exact_token_count": "false", "native_compaction": "false",
                "auto_compact_input_tokens": "0", "request_timeout_ms": "30000"}
        config["audio"] = {"provider": "voice", "conversation_model": "voice-fixture",
                           "voice_assets": str(assets), "provider_transcription": "true",
                           "transcribe_model": "fixture-transcriber"}
        if local_quiet:
            config["audio"]["provider_transcription"] = "false"
            del config["audio"]["transcribe_model"]
        if split:
            config["provider transcription"] = {
                "base_url": f"http://127.0.0.1:{transcription.port}/v1",
                "api_key": "${SNAG_TRANSCRIPTION_RECOGNIZER}",
                "request_timeout_ms": "30000"}
            config["audio"]["transcription_provider"] = "transcription"
            if split_stored:
                base = f"http://127.0.0.1:{transcription.port}/v1"
                config["provider transcription"] = {"base_url": base, "auth": "api_key"}
                auth = state / "session" / "auth"
                auth.mkdir(mode=0o700, parents=True)
                auth.parent.chmod(0o700)
                path = auth / "transcription.api_key.json"
                path.write_text(json.dumps({
                    "kind": "api_key", "base_url": base,
                    "access_token": transcription.credential, "refresh_token": "",
                    "account_id": "", "expires_at_ms": 0}))
                path.chmod(0o600)
        if count_correction or compact_activity:
            config["provider voice"]["exact_token_count"] = "true"
        if compact_activity:
            config["provider voice"]["native_compaction"] = "true"
        config["ui"] = {"typing_pause_ms": "50", "color": "never"}
        with (root / "config.ini").open("w") as output:
            config.write(output)
        environment = dict(os.environ, HOME=str(state), TERM="xterm-256color",
                           SNAG_VOICE_EVAL_OWNER="allow-live",
                           SNAG_VOICE_EVAL_INPUT=str(root / "input.pcm"),
                           SNAG_VOICE_EVAL_OUTPUT=str(root / "rendered.pcm"),
                           SNAG_VOICE_EVAL_UPLINK=str(root / "uplink.pcm"),
                           SNAG_RESIDENT_OUTPUT=str(root),
                           SNAG_TRANSCRIPTION_WORKING=working.credential,
                           SNAG_TRANSCRIPTION_VOICE=voice.credential)
        if split:
            environment["SNAG_TRANSCRIPTION_RECOGNIZER"] = transcription.credential
        if split_missing or split_stored:
            environment.pop("SNAG_TRANSCRIPTION_RECOGNIZER", None)
        for name in list(environment):
            if name.startswith("SNAG_TEST_RESIDENT_") or name in (
                    "SNAJPAGENT_DOTDIR", "SNAG_RESIDENT_INPUT_MANIFEST"):
                environment.pop(name, None)
        environment["SNAG_TEST_RESIDENT_TRANSCRIPTION_RELEASED"] = "1"
        environment.pop("SNAG_VOICE_EVAL_ECHO", None)
        if quiet_case:
            environment["SNAG_VOICE_EVAL_BACKEND"] = "1"
        if mode == "quiet-echo":
            environment["SNAG_VOICE_EVAL_ECHO"] = "1"
        if finished_boundary:
            environment["SNAG_TEST_RESIDENT_FINISH_AFTER_INPUT"] = "1"
        if receipt_case:
            environment["SNAG_TEST_RESIDENT_HOLD_SOURCE_RECEIPT"] = "1"
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
        child = subprocess.Popen([str(driver), *(["--debug"] if recording else []),
                                  "--config", str(root / "config.ini"),
                                  "--dotdir", str(state / "session"), "--provider", "working",
                                  "--no-listen", "--no-client", "Retain a synthetic idle task."],
                                 cwd=root, env=environment, stdin=slave, stdout=slave, stderr=slave)
        children = harness.FixtureChildren(child.pid)
        (root / "processes.json").write_text(json.dumps({
            "fixture_pid": os.getpid(), "cli_pid": child.pid, "state": str(state)}) + "\n")
        os.close(slave)
        slave = -1
        phase, control_at, observed_at = 0, None, None
        correction_checkpoint_at = None
        activity_injected = False
        empty_result_at = None
        began = time.monotonic()
        with (root / "terminal.bin").open("wb") as terminal:
            while child.poll() is None:
                if time.monotonic() - began > idle + 45:
                    raise TimeoutError("provider transcription fixture did not finish")
                if select.select([master], [], [], .01)[0]:
                    try:
                        chunk = os.read(master, 65536)
                        terminal.write(chunk)
                        if mode == "unavailable":
                            unavailable_output.extend(chunk)
                    except OSError:
                        pass
                events = trace()
                if not activity_injected and (result_activity and decision_waiting.is_set() or
                        finished_boundary and any(event["kind"] == "fixture_output_complete_wait"
                                                  for event in events)):
                    position = max(event["position"] + event["frames"] for event in events
                                   if event["kind"] == "capture") + 24000
                    with (root / "input.pcm").open("r+b") as input_file:
                        input_file.seek(position * 2)
                        input_file.write(question)
                    activity_injected = True
                if held_request and len([event for event in events
                                         if event["kind"] == "checkpoint"]) >= 2:
                    correction_checkpoint_at = correction_checkpoint_at or time.monotonic()
                    if time.monotonic() - correction_checkpoint_at > 2 and len(uploads) < 2:
                        raise AssertionError("obsolete model request blocked correction recognition")
                if result_activity and any(event["kind"] == "recognition" and
                                           event["current"] and event["text"] == ""
                                           for event in events):
                    empty_result_at = empty_result_at or time.monotonic()
                    if time.monotonic() - empty_result_at > 2 and len(decisions) < result_decisions:
                        raise AssertionError("superseded result decision lost its wakeup")
                if receipt_empty and len(decisions) >= 2 and any(
                        event["kind"] == "host_result" and event["result"].get("final")
                        for event in events):
                    empty_result_at = empty_result_at or time.monotonic()
                    if time.monotonic() - empty_result_at > 2 and not terminal_assessed.is_set():
                        raise AssertionError("consumed-source draft blocked the terminal result")
                if quiet_handoff and phase == 1 and any(
                        event["kind"] == "host_result" and event["result"].get("final") and
                        event["result"].get("call_id") == "quiet-work" for event in events):
                    empty_result_at = empty_result_at or time.monotonic()
                    if time.monotonic() - empty_result_at > 2 and not terminal_assessed.is_set():
                        raise AssertionError("correlated work result stranded behind paused speech")
                initial_complete = bool(requests)
                if phase == 0 and initial_complete and receipt_case:
                    paths = store_history.journal_paths(state / "session")
                    initial_complete = len(paths) == 1 and any(
                        row["type"] == "turn_completed" for row in store_history.read_events(paths[0]))
                if phase == 0 and initial_complete:
                    children.remember()
                    os.write(master, b"\x15/voice on\r")
                    phase = 1
                if phase == 1 and mode == "unavailable" and unavailable_reason in unavailable_output:
                    os.write(master, b"\x15/exit\r")
                    phase = 3
                if phase == 1 and mode in ("mute", "off") and pending.is_set():
                    if control_at is None:
                        os.write(master, b"\x15/voice " + mode.encode() + b"\r")
                        control_at = time.monotonic()
                    acknowledged = any(event["kind"] == "owner_exit" if mode == "off" else
                                       event["kind"] == "capture_gate" and event["muted"]
                                       for event in events)
                    if acknowledged:
                        release.set()
                    elif time.monotonic() - control_at > 3:
                        raise AssertionError("capture control waited for HTTP transcription")
                    if mode == "off" and acknowledged or mode == "mute" and any(
                            event["kind"] == "recognition" for event in events):
                        os.write(master, b"\x15/voice off\r")
                        phase = 2
                if phase == 1 and mode == "empty" and any(
                        event["kind"] == "recognition" for event in events):
                    observed_at = observed_at or time.monotonic()
                    if time.monotonic() - observed_at > .3:
                        os.write(master, b"\x15/voice off\r")
                        phase = 2
                delivered = sum(event["kind"] == "output_delivered" for event in events)
                if quiet_case and phase == 1 and len([e for e in events if
                        e["kind"] == "recognition" and e["current"]]) < 2 and \
                        any(event["kind"] == "capture" and event["position"] >= 20 * 24000
                            for event in events):
                    os.write(master, b"\x15/voice off\r")
                    phase = 2
                wanted = 2 if result_activity or finished_boundary or receipt_current or \
                    quiet_resume and not quiet_read else 1
                if phase == 1 and delivered == wanted:
                    observed_at = observed_at or time.monotonic()
                    if not quiet_read or time.monotonic() - observed_at >= .5:
                        os.write(master, b"\x15/voice off\r")
                        phase = 2
                if phase < 3 and any(event["kind"] == "owner_exit" for event in events):
                    os.write(master, b"\x15/exit\r")
                    phase = 3
            child.wait()
    except BaseException as error:
        failure = f"{type(error).__name__}: {error}"
    finally:
        stop.set()
        release.set()
        if children is not None:
            children.remember()
        if child and child.poll() is None:
            child.terminate()
            try:
                child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
        for resource in (children, transcription, voice, working):
            if resource is not None:
                try:
                    resource.close()
                except Exception as error:
                    failure = (failure or "") + f"; cleanup: {error}"
        for fd in (master, slave):
            if fd >= 0:
                os.close(fd)

    events = trace()
    starts = [event for event in events if event["kind"] == "asr_started"]
    recognized = [event for event in events if event["kind"] == "recognition"]
    exits = [event for event in events if event["kind"] == "owner_exit"]
    journals = store_history.journal_paths(state / "session")
    records = store_history.read_events(journals[0]) if len(journals) == 1 else []
    final_inputs = [row["data"]["event"]["text"] for row in records
                    if row["type"] == "voice_event" and
                    row["data"]["event"].get("type") == "voice_transcript" and
                    row["data"]["event"].get("speaker") == "user"]
    publications = [event for event in events if event["kind"] == "input_publication"]
    previews = {event["item_id"] for event in publications if
                event["event_type"] == "voice_caption" and event["status"] == 0}
    finals = [event for event in publications if event["event_type"] == "voice_transcript" and
              event["status"] == 0]
    previews_retired = len(finals) == len(final_inputs) and all(
        event["item_id"] in previews and event["preview_bytes"] == 0 for event in finals)
    originals = root / "resident-input-16k.pcm"
    source = originals.read_bytes() if originals.exists() else b""
    exact_uploads = len(uploads) == len(starts) and bool(uploads)
    for upload, start in zip(uploads, starts):
        expected = source[2 * start["first_sample"]:2 * start["through_sample"]]
        exact_uploads = exact_uploads and upload == expected
    recognition_covered = exact_uploads
    if local_quiet:
        # These are actual local decodes, not fixture transcripts. Successful
        # intervals must cover the entire pending source without a crop or gap.
        recognition_covered = not uploads and len(starts) == 2 and starts[0]["first_sample"] == 0
        if len(starts) == 2:
            recognition_covered = recognition_covered and \
                starts[1]["first_sample"] == starts[0]["through_sample"] and \
                len(source) >= starts[1]["through_sample"] * 2
    outputs = list(root.glob("resident-output-*.pcm"))
    generated = outputs[0].read_bytes() if len(outputs) == 1 else b""
    rendered = (root / "rendered.pcm").read_bytes() if (root / "rendered.pcm").exists() else b""
    exact_output = retained_stream(rendered, generated, events)
    if quiet_case and not quiet_pending:
        dispositions = [event for event in events if event["kind"] ==
                        ("output_resumed" if quiet_resume else "output_discarded")]
        paused = [event for event in events if event["kind"] == "output_paused"]
        exact_output = len(outputs) == (1 if quiet_read else 2) and len(dispositions) == len(paused) == 1
        position = 0
        if exact_output:
            old = root / (dispositions[0]["item_id"] + ".pcm")
            cut = paused[0]["device_delivered_frames"] * 2
            remaining = [path for path in outputs if path != old]
            exact_output = 0 < cut < old.stat().st_size and len(remaining) == (0 if quiet_read else 1)
            parts = [old.read_bytes()[:cut]]
            if quiet_resume:
                parts.append(old.read_bytes()[cut:])
            if not quiet_read:
                parts.append(remaining[0].read_bytes())
            for part in parts:
                offset = rendered.find(part, position)
                exact_output = exact_output and bool(part) and offset >= position and \
                    offset % 2 == 0 and not any(rendered[position:offset])
                position = offset + len(part) if offset >= 0 else position
            exact_output = exact_output and not any(rendered[position:])
    if result_activity or finished_boundary or receipt_current:
        position = 0
        exact_output = len(outputs) == 2
        for event in (event for event in events if event["kind"] == "output_delivered"):
            part = (root / (event["item_id"] + ".pcm")).read_bytes()
            offset = rendered.find(part, position)
            if not part or offset < position or any(rendered[position:offset]):
                exact_output = False
                break
            position = offset + len(part)
        exact_output = exact_output and not any(rendered[position:])
    failed_response = mode in ("error", "invalid", "nul")
    inactive = failed_response or mode in ("mute", "off", "empty")
    passed = (not failure and child.returncode == 0 and len(exits) == 1 and
              bool(exits[0]["status"]) == failed_response and recognition_covered and
              len(uploads) == (0 if local_quiet else 3 if receipt_case else
                              2 if quiet_case or mode == "correction" or held_request or
                              finished_boundary else 1) and
              len(requests) == (2 if local_work or mode == "work" or result_activity or receipt_case or
                               quiet_handoff and not (quiet_rejected or quiet_read) else 1) and
              len(decisions) == (0 if inactive else result_decisions if result_activity else
                                 len(decisions) if receipt_case or local_work else
                                 4 if quiet_resume and not quiet_read else 3 if quiet_handoff else
                                 2 if background_rejection or quiet_case or mode == "work" or decision_correction or
                                 finished_boundary else 1))
    wanted_inputs = (0 if inactive else
                     2 if finished_boundary or receipt_current or quiet_case and not quiet_pending else 1)
    passed = passed and len(final_inputs) == wanted_inputs
    passed = passed and "untrusted-private-pointer" not in json.dumps(events + decisions + records)
    if inactive:
        passed = passed and not generated and not any(event["kind"] == "source_consumed"
                                                    for event in events)
    else:
        passed = passed and exact_output
    playback_states = []
    if finished_boundary:
        for request in decisions[1:]:
            for item in request["input"]:
                for part in item.get("content", []):
                    if not isinstance(part, dict):
                        continue
                    try:
                        value = json.loads(part.get("text", ""))
                    except ValueError:
                        continue
                    if isinstance(value, dict) and value.get("kind") == "playback_state":
                        playback_states.append(value)
        held = [event for event in events if event["kind"] == "fixture_output_complete_wait"]
        released = [event for event in events if event["kind"] == "fixture_output_complete_release"]
        passed = passed and len(held) == len(released) == 1 and not playback_states
        if held:
            first = (root / (held[0]["item_id"] + ".pcm")).read_bytes()
            passed = passed and len(first) // 2 == held[0]["generated_frames"] == \
                held[0]["device_delivered_frames"]
    passed = passed and previews_retired
    if mode in ("idle", "long-idle"):
        passed = passed and starts[0]["first_sample"] == 0 and len(uploads[0]) > 35 * 32000
    if mode == "long-idle":
        passed = passed and len(uploads[0]) > 12 * 1024 * 1024 and formats == ["flac"]
    if mode == "correction":
        passed = passed and starts[0]["first_sample"] == starts[1]["first_sample"] == 0
        passed = passed and uploads[1].startswith(uploads[0]) and any(
            event["kind"] == "recognition" and event["status"] == 1 for event in events)
        passed = passed and "Old request." not in json.dumps(decisions)
        passed = passed and "New corrected request." in json.dumps(decisions)
    if mode == "empty":
        passed = passed and len(recognized) == 1 and recognized[0]["text"] == ""
    if held_request:
        stale = [event for event in events if event["kind"] == "voice_decision" and
                 not event["current"]]
        passed = passed and decision_waiting.is_set() and decision_closed.is_set()
        passed = passed and len(stale) == 1 and stale[0]["status"] == 1
    if request_correction:
        passed = passed and starts[0]["first_sample"] == starts[1]["first_sample"] == 0
        passed = passed and uploads[1].startswith(uploads[0]) and len(outputs) == 1
        passed = passed and final_inputs == [
            "What is two plus two? Actually, what is three plus three?"]
        passed = passed and "Actually, what is three plus three?" in json.dumps(decisions[-1])
    if count_correction:
        passed = passed and len(counts) == 2
    if compact_activity:
        passed = passed and len(counts) == 3 and len(compacts) == 1
        passed = passed and "What is two plus two?" in json.dumps(decisions[-1]["input"])
        passed = passed and "Two plus two is four." in json.dumps(decisions[-1]["input"])
        passed = passed and not any(row["type"] == "voice_event" and
                                    row["data"]["event"].get("operation") == "resident_context_compacted"
                                    for row in records)
    if result_activity:
        passed = passed and final_inputs == ["What is two plus two?"] and len(outputs) == 2
        passed = passed and recognized[-1]["text"] == "" and activity_injected
        passed = passed and "The background result is saffron." in json.dumps(decisions[1:])
    if mode == "secret":
        secret = transcription.credential if split else voice.credential
        passed = passed and secret not in json.dumps(events + decisions + records)
        passed = passed and "The fixture secret is" in json.dumps(decisions)
    if mode == "work":
        passed = passed and "Please inspect the clock label." in json.dumps(requests[-1])
        passed = passed and "The check is complete." in json.dumps(decisions[-1])
        passed = passed and len([event for event in events
                                if event["kind"] == "source_consumed"]) == 1
    if quiet_case:
        pauses = [event for event in events if event["kind"] == "output_paused"]
        passed = passed and len(pauses) == (0 if quiet_pending else 1)
        passed = passed and len(starts) == len(recognized) == 2
        if len(starts) == 2:
            passed = passed and starts[0]["through_sample"] < 6.5 * 16000
            passed = passed and starts[1]["through_sample"] > 6.5 * 16000
        if quiet_pending:
            passed = passed and (local_open or local_work or
                                 decision_waiting.is_set() and decision_closed.is_set())
            passed = passed and len(outputs) == 1
            if local_quiet:
                final = final_inputs[0].lower() if len(final_inputs) == 1 else ""
                wanted = "battery" if local_work else "actually" if local_correction else "status"
                initial = "inspect" in final and "label" in final if local_work else \
                    "plus" in final and ("2" in final or "two" in final)
                passed = passed and initial and wanted in final
                windows = [event for event in events if event["kind"] == "recognition_window"]
                passed = passed and len(windows) == 1
                if local_correction:
                    passed = passed and ("3" in final or "three" in final)
                if len(windows) == 1:
                    passed = passed and windows[0]["source_first_sample"] == 0 and \
                        windows[0]["first_sample"] == starts[0]["through_sample"] and \
                        windows[0]["through_sample"] == starts[1]["through_sample"]
                reclaims = [event for event in events if event["kind"] == "source_reclaimed"]
                passed = passed and bool(reclaims) and reclaims[0]["first_sample"] == \
                    starts[1]["through_sample"]
                if local_work:
                    source_prompt = next((item["content"] for item in reversed(requests[-1]["input"])
                                          if item.get("role") == "user" and
                                          isinstance(item.get("content"), str) and
                                          item["content"].startswith("Spoken-source text")), "")
                    passed = passed and len(decisions) in (3, 4) and terminal_assessed.is_set() and \
                        bool(final_inputs) and final_inputs[0] in source_prompt and len([e for e in events if
                            e["kind"] == "source_consumed"]) == 1
            else:
                passed = passed and starts[-1]["first_sample"] == 0
                passed = passed and uploads[-1].startswith(uploads[0])
                passed = passed and final_inputs == ["What is two plus two? What is the status?"]
        else:
            passed = passed and final_inputs == ["What is two plus two?", quiet_question]
        if quiet_handoff:
            passed = passed and terminal_assessed.is_set()
            consumed = [event for event in events if event["kind"] == "source_consumed"]
            passed = passed and len(consumed) == 1
    if receipt_case:
        # Public completion may precede the correlated terminal result. Assess
        # each only once and answer only the latter, whether they coalesce or not.
        passed = passed and 3 <= len(decisions) <= 4 and terminal_assessed.is_set()
        held = [event for event in events if event["kind"] == "fixture_source_receipt_wait"]
        released = [event for event in events if event["kind"] == "fixture_source_receipt_release"]
        consumed = [event for event in events if event["kind"] == "source_consumed"]
        passed = passed and len(held) == len(released) == len(consumed) == 1
        expected_inputs = ["Please inspect the clock label."]
        if receipt_current:
            expected_inputs.append("What is two plus two?")
        passed = passed and final_inputs == expected_inputs and len(recognized) == 3
        expected_text = "" if receipt_empty else "What is two plus two?"
        passed = passed and recognized[-1]["text"] == expected_text
        if len(starts) == 3 and consumed and released:
            passed = passed and starts[0]["first_sample"] == starts[1]["first_sample"] == 0
            passed = passed and starts[2]["first_sample"] == consumed[0]["through_sample"]
            passed = passed and starts[1]["through_sample"] == starts[2]["through_sample"]
            passed = passed and recognized[1]["revision"] == recognized[2]["revision"]
            passed = passed and released[0]["recognized_revision"] == released[0]["capture_revision"]
        source_states = []
        for request in decisions[1:]:
            for item in request["input"]:
                for part in item.get("content", []):
                    if not isinstance(part, dict):
                        continue
                    try:
                        value = json.loads(part.get("text", ""))
                    except ValueError:
                        continue
                    if isinstance(value, dict) and value.get("kind") == "source_state":
                        source_states.append(value)
        if receipt_empty:
            passed = passed and len(source_states) == len(decisions) - 1 and all(
                state["recognized_source_current"] is False and
                state["recognized_revision"] == state["capture_revision"] and
                state["recognized_first_sample"] == 0 and
                state["uncommitted_first_sample"] == consumed[0]["through_sample"]
                for state in source_states)
        else:
            passed = passed and not source_states
    if mode == "mute":
        gate = next((i for i, event in enumerate(events)
                     if event["kind"] == "capture_gate" and event["muted"]), -1)
        passed = passed and gate >= 0 and not any(event["kind"] == "capture"
                                                  for event in events[gate + 1:])
    if mode == "unavailable":
        passed = (not failure and child.returncode == 0 and len(requests) == 1 and
                  not uploads and not decisions and not events and
                  unavailable_reason in unavailable_output)
    if split:
        passed = passed and len(transcription_requests) == len(uploads)
        if not split_missing:
            terminal_text = (root / "terminal.bin").read_bytes()
            passed = passed and b"audio to transcription" in terminal_text and \
                b"context go to voice" in terminal_text
    if mode != "unavailable":
        recognizer = "local" if local_quiet else "transcription" if split else "voice"
        started = [row["data"] for row in records if row["type"] == "voice_event" and
                   row["data"]["event"].get("type") == "voice_started"]
        passed = passed and len(started) == 1 and started[0]["provider"] == "voice" and \
            started[0]["model"] == "voice-fixture" and \
            (local_quiet or started[0]["event"].get("transcription_provider") == recognizer and
             started[0]["event"].get("requested_transcription_model") == "fixture-transcriber")
    if background_rejection:
        voice_events = [record["data"]["event"] for record in records if record["type"] == "voice_event"]
        notices = [event for event in voice_events if event.get("operation") == "local_notice" and
                   event.get("notice", {}).get("type") == "voice_background_input_rejected"]
        passed = passed and len(notices) == 1 and notices[0]["notice"]["code"] == "missing_required_parameter"
    recording_ok = None
    if requested_mode == "success" or recording:
        sidecars = list(journals[0].parent.glob("voice-audio-*")) if journals else []
        notices = [row["data"]["event"]["notice"] for row in records
                   if row["type"] == "voice_event" and
                   row["data"]["event"].get("operation") == "local_notice" and
                   row["data"]["event"].get("notice", {}).get("type", "").startswith("voice_recording_")]
        if not recording:
            recording_ok = not sidecars and not notices
        else:
            try:
                folder = journals[0].parent
                assert len(notices) == 2 and len(sidecars) == 3
                opened, finished = notices
                assert opened["type"] == "voice_recording_started"
                assert finished["type"] == "voice_recording_finished" and not finished["incomplete"]
                assert opened["sample_rate"] == 24000 and opened["channels_per_file"] == 1
                assert 0 < opened["monotonic_ms"] < opened["utc_ms"]
                assert all(not x.is_symlink() and x.stat().st_mode & 0o777 == 0o600 for x in sidecars)
                sizes = [finished["microphone_frames"], finished["playback_frames"]]
                mic = (folder / opened["microphone"]).read_bytes()
                play = (folder / opened["playback"]).read_bytes()
                assert sizes == [len(mic)//2, len(play)//2] and all(sizes)
                assert question in mic, "raw microphone differs from the original synthetic speech"
                assert play in (root / "rendered.pcm").read_bytes()
                assert not any(play) if mode == "mute" else any(play)
                end = [0, 0]
                offsets = [0, 0]
                lines = (folder / opened["index"]).read_text().splitlines()
                assert lines[0] == "track\tcallback_frame\tframes\tmonotonic_ms\tfile_frame"
                for line in lines[1:]:
                    track, first, frames, stamp, offset = map(int, line.split("\t"))
                    assert offset == offsets[track] and first >= end[track]
                    assert 0 < frames <= 480 and stamp >= opened["monotonic_ms"] - 20
                    end[track] = first + frames
                    offsets[track] += frames
                assert offsets == sizes
                if mode == "mute":
                    assert end[0] < end[1], "muted time was not excluded from the raw mic file"
                assert not any(x.name in json.dumps(decisions + requests) for x in sidecars)
                recording_ok = True
            except (AssertionError, KeyError, IndexError, OSError, ValueError) as error:
                failure = f"debug recording: {type(error).__name__} {error}"
                recording_ok = False
        passed = passed and recording_ok
    work_call_outputs = []
    if mode == "work" and len(decisions) >= 2:
        work_call_outputs = [json.loads(item["output"])
                             for item in decisions[-1].get("input", [])
                             if item.get("type") == "function_call_output" and
                             item.get("call_id") == "transcribed-work"]
        passed = passed and len(work_call_outputs) == 1 and \
            work_call_outputs[0].get("kind") == "correlated_working_result" and \
            work_call_outputs[0].get("terminal") is True
    report = {"mode": selected_mode, "failure": failure, "passed": passed,
              "debug_recording_verified": recording_ok,
              "separate_transcription_provider": split,
              "transcription_requests": len(transcription_requests),
              "exit_code": child.returncode if child else None, "uploads": len(uploads),
              "recognition_route": "local" if local_quiet else "provider",
              "exact_uploads": None if local_quiet else exact_uploads,
              "recognition_source_covered": recognition_covered, "exact_output": exact_output,
              "working_requests": len(requests), "voice_requests": len(decisions),
              "correlated_terminal_assessed": (terminal_assessed.is_set()
                                              if quiet_handoff or receipt_case or local_work else None),
              "recognition": recognized, "owner_exits": exits, "final_inputs": final_inputs,
              "input_publications": publications, "previews_retired": previews_retired,
              "held_request_connection_closed": decision_closed.is_set(),
              "count_requests": len(counts),
              "compact_requests": len(compacts),
              "completed_output_pending_states": playback_states,
              "upload_formats": formats, "encoded_sizes": encoded_sizes,
              "physical_audio": False, "external_provider_calls": 0}
    if mode == "work":
        report["work_call_outputs"] = work_call_outputs
    (root / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    (root / "voice-requests.json").write_text(json.dumps(decisions, indent=2) + "\n")
    (root / "working-requests.json").write_text(json.dumps(requests, indent=2) + "\n")
    (root / "context-requests.json").write_text(json.dumps({
        "counts": counts, "compacts": compacts}, indent=2) + "\n")
    print(json.dumps({"root": str(root), **report}, indent=2))
    return passed


if __name__ == "__main__":
    modes = ("success", "idle", "long-idle", "work", "correction", "empty", "error", "invalid", "nul",
             "mute", "off", "secret", "decision-correction", "count-correction", "result-activity",
             "compact-activity", "finished-boundary", "background-rejection", "receipt-empty", "receipt-current", "unavailable",
             "quiet", "quiet-echo", "quiet-pending", "quiet-work", "quiet-rejected", "quiet-work-resume",
             "quiet-read-resume", "local-quiet-pending", "local-quiet-correction",
             "local-open-continuation", "local-work-continuation")
    modes += ("debug-recording-success", "debug-recording-mute")
    modes += tuple("split-" + mode for mode in (
        "success", "correction", "secret", "mute", "off", "error", "stored", "missing"))
    if len(sys.argv) != 5 or sys.argv[4] not in modes:
        raise SystemExit("usage: test_resident_transcription.py DRIVER SYNTHESIZER ASSETS MODE")
    raise SystemExit(0 if run(*(Path(arg).resolve() for arg in sys.argv[1:4]), sys.argv[4]) else 1)
