#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""One opt-in full CLI voice replay with a deterministic working HTTP service."""

import configparser
from datetime import datetime, timezone
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import select
import shutil
import struct
import subprocess
import sys
import termios
import time

import voice_eval

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
import store_history
import tmux_terminal as harness


ANSWER = "The synthetic Copper Otter inspection found a CR2032 battery. No external actions taken."


def configuration(path, provider, port):
    source = configparser.ConfigParser(interpolation=None, strict=False)
    if not source.read(path):
        raise ValueError("owner evaluation configuration is unavailable")
    if provider == "-":
        provider = source.get("audio", "provider", fallback="")
    name = "provider " + provider
    if not provider or name not in source:
        raise ValueError("owner evaluation needs a named audio provider")
    selected = dict(source[name])
    key = selected.get("api_key", "").strip()
    if not key or key.startswith(('"', "'")):
        raise ValueError("owner evaluation needs an environment or file key reference")
    if not re.fullmatch(r"\$\{[A-Za-z_][A-Za-z0-9_]*\}", key):
        selected["api_key"] = str((path.parent / Path(key).expanduser()).resolve(strict=True))
    config = configparser.ConfigParser(interpolation=None)
    config["agent"] = {"model": "host-model", "read_agents_md": "false"}
    config["provider owner-fixture"] = {
        "base_url": f"http://127.0.0.1:{port}/v1",
        "api_key": "${SNAG_VOICE_EVAL_WORKING_KEY}",
        "connect_timeout_ms": "1000", "idle_timeout_ms": "5000",
        "request_timeout_ms": "15000", "exact_token_count": "false",
        "native_compaction": "false", "auto_compact_input_tokens": "0",
    }
    config["provider voice-eval"] = selected
    config["audio"] = dict(source["audio"]) if "audio" in source else {}
    config["audio"]["provider"] = "voice-eval"
    config["ui"] = {"typing_pause_ms": "50", "color": "never"}
    return config


def assess(records, requests, exit_code, output_bytes, active_frames):
    events = [row["data"]["event"] for row in records if row["type"] == "voice_event"]
    handoffs = [e for e in events if e.get("operation") == "working_request"]
    results = [e for e in events if e.get("type") == "voice_result"]
    assistants = [e.get("text", "") for e in events
                  if e.get("type") == "voice_transcript" and e.get("speaker") == "assistant"]
    turns = [r for r in records if r["type"] == "response_started"]
    failures = []
    if exit_code != 0:
        failures.append("owned CLI did not exit successfully")
    if len(handoffs) != 1:
        failures.append("expected one voice work request")
    if len(requests) != 2 or len(turns) != 2:
        failures.append("voice request did not dispatch exactly one real working HTTP turn")
    call = handoffs[0].get("source", {}).get("call_id") if len(handoffs) == 1 else None
    matched = [e for e in results if call and e.get("call_id") == call and
               e.get("status") == "completed" and "CR2032" in e.get("text", "")]
    if not matched:
        failures.append("correlated working result was not returned to voice")
    result_index = events.index(matched[0]) if matched else len(events)
    if not any(e.get("type") == "voice_transcript" and e.get("speaker") == "assistant" and
               re.search(r"\bc\s*r[\s-]*(2032|twenty[\s-]+thirty[\s-]+two|"
                         r"two[\s-]+zero[\s-]+three[\s-]+two)\b",
                         e.get("text", ""), re.IGNORECASE)
               for e in events[result_index + 1:]):
        failures.append("voice did not report the returned battery fact")
    request = handoffs[0].get("source", {}).get("request", "").lower() if handoffs else ""
    if not all(word in request for word in ("copper", "otter", "battery")):
        failures.append("delegation did not preserve the synthetic requested subject")
    if not output_bytes or not active_frames:
        failures.append("no active rendered media")
    starts = [e for e in events if e.get("type") == "voice_started"]
    if len(starts) != 1:
        failures.append("expected one voice connection, without renewal")
    metrics = [e for e in events if e.get("reason") == "connection_finished"]
    return {"passed": not failures, "failures": failures, "handoffs": len(handoffs),
            "working_http_requests": len(requests), "working_turns": len(turns),
            "assistant_transcripts": assistants, "media_metrics": metrics,
            "rendered_bytes": output_bytes, "rendered_active_frames": active_frames}


def run(args):
    if not args.allow_live:
        raise ValueError("owner evaluation requires --allow-live")
    voice_eval.validate_fixtures(args.fixtures)
    driver = args.driver.resolve(strict=True)
    reader = args.reader.resolve(strict=True)
    source = args.config.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(mode=0o700, parents=True, exist_ok=False)
    state = output / "state"
    state.mkdir()
    # Pin both consumers before launch; another build may remove test executables.
    binary = output / "voice-eval-driver"
    shutil.copy2(driver, binary)
    shutil.copy2(reader, output / "history-reader")
    store_history.READER = output / "history-reader"
    pcm = output / "input.pcm"
    pcm.write_bytes(bytes(48000) + (args.fixtures / "delegation.pcm").read_bytes())
    provider = harness.FakeResponses(credential="synthetic-working-fixture-key")
    requests = []

    def reply(handler, request, sequence):
        requests.append({"sequence": sequence, "monotonic_ns": time.monotonic_ns(),
                         "request": request})
        text = ("The synthetic Copper Otter battery inspection is pending. No result yet."
                if len(requests) == 1 else ANSWER)
        time.sleep(.25)
        provider.reply(handler, provider.response_body(sequence, text).encode(), close_header=True)

    provider.runtime_handler = reply
    child = None
    children = None
    master = slave = -1
    report = {
        "schema": 1, "case": "owner", "started_utc": datetime.now(timezone.utc).isoformat(),
        "driver_sha256": voice_eval.digest(binary), "input_sha256": voice_eval.digest(pcm),
        "planned_voice_connections": 1, "diagnostic_retries": 0,
        "production_retry_policy": "retained; multiple connections fail the case",
        "limitations": ["Physical audio is replaced by paced files; no hardware is opened.",
                        "The real working HTTP turn returns synthetic text and executes no tools.",
                        "Rendered byte counts do not prove spoken content or physical audibility.",
                        "Provider recognition and exact playback position remain provider-dependent."],
    }
    voice_eval.write_json(output / "report.json", report)
    try:
        config = configuration(source, args.provider, provider.port)
        config_path = output / "config.ini"
        with config_path.open("x") as stream:
            config.write(stream)
        env = dict(os.environ, TERM="xterm-256color", SNAG_VOICE_EVAL_OWNER="allow-live",
                   SNAG_VOICE_EVAL_INPUT=str(pcm), SNAG_VOICE_EVAL_OUTPUT=str(output / "rendered.pcm"),
                   SNAG_VOICE_EVAL_UPLINK=str(output / "uplink.pcm"),
                   SNAG_VOICE_EVAL_WORKING_KEY="synthetic-working-fixture-key")
        for name in ("SNAJPAGENT_DOTDIR", "SNAJPAGENT_TEST_OPENAI_BASE"):
            env.pop(name, None)
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
        with (output / "terminal.bin").open("xb") as terminal:
            child = subprocess.Popen([
                str(binary), "--config", str(config_path), "--dotdir", str(state),
                "--provider", "owner-fixture", "--debug", "--no-listen", "--no-client",
                "Record the synthetic pending task: inspect the Copper Otter battery. "
                "Nothing has been inspected; the test working service returns fixture results.",
            ], cwd=output, env=env, stdin=slave, stdout=slave, stderr=slave)
            children = harness.FixtureChildren(child.pid)
            os.close(slave)
            slave = -1
            report["pid"] = child.pid
            voice_eval.write_json(output / "report.json", report)

            def pump(seconds):
                end = time.monotonic() + seconds
                while child.poll() is None and time.monotonic() < end:
                    children.remember()
                    delay = max(0, min(.05, end - time.monotonic()))
                    ready, _, _ = select.select([master], [], [], delay)
                    if ready:
                        try:
                            data = os.read(master, 65536)
                        except OSError:
                            break
                        if not data:
                            break
                        terminal.write(data)

            deadline = time.monotonic() + 15
            while not requests and child.poll() is None and time.monotonic() < deadline:
                pump(.1)
            if not requests:
                raise RuntimeError("initial synthetic working turn did not start")
            pump(1)
            os.write(master, b"/voice on\r")
            deadline = time.monotonic() + 20
            while not (output / "rendered.pcm").exists() and time.monotonic() < deadline:
                pump(.1)
                if child.poll() is not None:
                    break
            if not (output / "rendered.pcm").exists():
                raise RuntimeError("voice did not open the file-backed device")
            pump(35)
            os.write(master, b"/voice off\r")
            pump(3)
            os.write(master, b"/exit\r")
            pump(8)
            if child.poll() is None:
                raise RuntimeError("owned CLI did not exit after the bounded replay")
    except (OSError, ValueError, RuntimeError, KeyboardInterrupt) as error:
        report["runner_failure"] = type(error).__name__ + ": " + str(error)
    finally:
        if child is not None and child.poll() is None:
            try:
                os.write(master, b"\x15/voice off\r/exit\r")
                child.wait(timeout=3)
            except (OSError, subprocess.TimeoutExpired):
                child.terminate()
                try:
                    child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait()
            report["forced_owned_process_cleanup"] = True
        if children is not None:
            try:
                children.close()
            except (OSError, AssertionError) as error:
                report["cleanup_failure"] = str(error)
        for fd in (master, slave):
            if fd >= 0:
                os.close(fd)
        try:
            provider.close()
        except AssertionError as error:
            report["fixture_close_failure"] = str(error)
        report["exit_code"] = child.returncode if child else None
        report["working_http_requests"] = len(requests)
        voice_eval.write_json(output / "working-requests.json", requests)
        try:
            journals = store_history.journal_paths(state)
            records = store_history.read_events(journals[0]) if len(journals) == 1 else []
            rendered = output / "rendered.pcm"
            active_frames = 0
            if rendered.exists():
                with rendered.open("rb") as stream:
                    for block in iter(lambda: stream.read(65536), b""):
                        active_frames += sum(abs(sample[0]) > 64
                                             for sample in struct.iter_unpack("<h", block))
            report.update(assess(records, requests, report["exit_code"],
                                 rendered.stat().st_size if rendered.exists() else 0,
                                 active_frames))
            voice_eval.write_json(output / "events.json", records)
        except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
            report.update(passed=False, history_failure=str(error))
        if any(report.get(key) for key in (
                "runner_failure", "cleanup_failure", "fixture_close_failure")) or provider.failure:
            report["passed"] = False
        report["fixture_error"] = str(provider.failure) if provider.failure else None
        report["ended_utc"] = datetime.now(timezone.utc).isoformat()
        voice_eval.write_json(output / "report.json", report)
    print(f"voiceeval owner: {'PASS' if report.get('passed') else 'FAIL'}; evidence in {output}")
    return 0 if report.get("passed") else 1
