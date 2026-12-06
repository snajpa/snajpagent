#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Opt-in native voice evaluation; offline fixture preparation and assertions."""

import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys


PROMPTS = {
    "recall": "What are we doing in this session?",
    "delegation": (
        "Please inspect the Copper Otter project files and report which battery type it uses."
    ),
    "barge": "Explain in detail how a pendulum clock works.",
}
CASES = ("silence", "recall", "delegation", "barge")
LIMITATIONS = [
    "Native provider generation pause and heard-position truncation remain unqualified.",
    "Synthetic media does not qualify physical-room echo cancellation or speaker timbre.",
    "Startup, progress publication and context serialization use the session owner; "
    "the driver supplies the synthetic working progress.",
    "The driver returns a canned result; working-model execution and durable steering are not run.",
    "Public Realtime providers are outside this native evaluation.",
]


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(65536), b""):
            result.update(block)
    return result.hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def prepare(directory):
    """Use an installed offline synthesizer, writing files without device playback."""
    ffmpeg = shutil.which("ffmpeg")
    synthesizer = shutil.which("say") if sys.platform == "darwin" else shutil.which("espeak-ng")
    if not ffmpeg or not synthesizer:
        raise ValueError("prepare needs ffmpeg and macOS say or espeak-ng; nothing is installed")
    directory.mkdir(mode=0o700, parents=True, exist_ok=False)
    manifest = {"format": "s16le", "rate": 24000, "channels": 1, "fixtures": {}}
    for name, text in PROMPTS.items():
        source = directory / (name + ".wav")
        pcm = directory / (name + ".pcm")
        if sys.platform == "darwin":
            source = directory / (name + ".aiff")
            command = [synthesizer, "-o", str(source), text]
        else:
            command = [synthesizer, "-w", str(source), text]
        subprocess.run(command, check=True, timeout=30, stdout=subprocess.DEVNULL)
        subprocess.run([
            ffmpeg, "-nostdin", "-v", "error", "-i", str(source), "-ac", "1",
            "-ar", "24000", "-f", "s16le", str(pcm),
        ], check=True, timeout=30, stdout=subprocess.DEVNULL)
        manifest["fixtures"][name] = {
            "text": text, "sha256": digest(pcm), "bytes": pcm.stat().st_size,
        }
    manifest["synthesizer"] = Path(synthesizer).name
    write_json(directory / "manifest.json", manifest)
    validate_fixtures(directory)
    return manifest


def validate_fixtures(directory):
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
    if (manifest.get("format"), manifest.get("rate"), manifest.get("channels")) != (
            "s16le", 24000, 1):
        raise ValueError("fixtures must be 24 kHz mono signed 16-bit little-endian PCM")
    for name, text in PROMPTS.items():
        entry = manifest.get("fixtures", {}).get(name, {})
        path = directory / (name + ".pcm")
        size = path.stat().st_size
        # A sentence longer than 15 seconds cannot leave enough time for the bounded reply.
        if (entry.get("text") != text or entry.get("sha256") != digest(path) or
                entry.get("bytes") != size or not 4800 <= size <= 720000 or size % 2):
            raise ValueError(f"invalid or changed synthetic fixture: {name}")
    return manifest


def read_events(path):
    events = []
    previous = -1
    with path.open(encoding="utf-8") as handle:
        for line in handle:
            event = json.loads(line)
            if (not isinstance(event, dict) or not isinstance(event.get("ms"), int) or
                    event["ms"] < previous or not isinstance(event.get("data"), dict)):
                raise ValueError("invalid or out-of-order driver evidence")
            previous = event["ms"]
            events.append(event)
    return events


def selected(events, kind, event_type=None):
    return [event for event in events if event.get("kind") == kind and (
        event_type is None or event["data"].get("type") == event_type)]


def turns(events, role):
    return [event for event in selected(events, "provider", "turn.done")
            if event["data"].get("turn", {}).get("role") == role]


def text_of(turn):
    return turn["data"].get("turn", {}).get("transcript", "")


def message_text(item):
    content = item.get("content", []) if isinstance(item, dict) else []
    text = (content[0].get("text", "") if isinstance(content, list) and content and
            isinstance(content[0], dict) else "")
    return text if isinstance(text, str) else ""


def owner_background(data):
    packets = data.get("events", [])
    if data.get("constructor") != "session_owner" or not isinstance(packets, list) or not packets:
        return False
    for packet in packets:
        if (not isinstance(packet, dict) or packet.get("type") != "session.context.append" or
                packet.get("channel") != "developer"):
            return False
        try:
            text = message_text(packet)
            _, separator, body = text.partition("\n")
            snapshot = json.loads(body) if separator else None
        except (TypeError, ValueError):
            return False
        if not isinstance(snapshot, dict) or snapshot.get("kind") != "working_context_update":
            return False
    return True


def assess(name, events, returncode):
    """Fixed-scenario assertions, not a general model-based judge or phrase filter."""
    failures = []

    def require(condition, message):
        if not condition:
            failures.append(message)

    finished = selected(events, "finished")
    configs = selected(events, "configuration")
    require(returncode == 0, f"driver exit status {returncode}")
    for failure in selected(events, "failure"):
        require(False, "driver failure: " + str(failure["data"].get("phase", "unknown")) +
                ": " + str(failure["data"].get("message", "")))
    require(not selected(events, "provider", "error"), "provider reported an error")
    require(len(configs) == 1 and configs[0]["data"].get("case") == name,
            "one matching configuration record required")
    require(len(finished) == 1, "complete bounded run required")
    require(len(selected(events, "media_ready")) == 1, "media never became ready")
    updates = selected(events, "context_sent")
    require(len(updates) == 1, "background update not sent")
    update = updates[0]["data"] if len(updates) == 1 else {}
    require(owner_background(update), "background update bypassed the session owner")
    startup = selected(events, "host_startup")
    host = startup[0]["data"] if len(startup) == 1 else {}
    item = host.get("item", {})
    item = item if isinstance(item, dict) else {}
    require(host.get("constructor") == "session_owner" and
            item.get("role") == "developer", "session-owner startup framing missing")
    text = message_text(item)
    snapshot = {}
    try:
        body, marker, _ = text.partition("\nHost session context:")
        snapshot = json.loads(body) if marker else {}
    except (TypeError, ValueError):
        pass
    history = snapshot.get("conversation_history", []) if isinstance(snapshot, dict) else []
    require(isinstance(history, list) and len(history) >= 2 and
            all(isinstance(entry, dict) and entry.get("role") in ("user", "assistant")
                for entry in history),
            "startup lost quoted conversation roles")
    require("Copper Otter" in json.dumps(history) and "blue" in json.dumps(history),
            "startup lost synthetic conversation history")
    final = finished[0]["data"] if len(finished) == 1 else {}
    require(final.get("decoded_active") == final.get("played_active"),
            "decoded reply audio was discarded before reaching the output sink")
    require(not selected(events, "notice", "voice_interrupted"),
            "local classification interrupted the native stream")
    require(final.get("captured_frames", 0) >= 240000, "less than ten seconds of capture")
    users = turns(events, "user")
    assistants = turns(events, "assistant")
    handoffs = selected(events, "notice", "voice_handoff")
    outputs = selected(events, "provider", "output_transcript.added")
    assistant_starts = [event for event in selected(events, "provider", "turn.created")
                        if event["data"].get("turn", {}).get("role") == "assistant"]
    results = selected(events, "result_sent")
    metrics = selected(events, "media")
    input_starts = selected(events, "input_started")
    speech = " ".join(text_of(turn) for turn in assistants)
    user_text = " ".join(text_of(turn) for turn in users).lower()

    if name == "silence":
        require(not users and not selected(events, "provider", "input_transcript.added"),
                "user transcript generated from zero PCM")
        require(not assistants and not outputs and not assistant_starts,
                "unsolicited assistant response to background data")
        require(not handoffs, "unsolicited delegation")
        require(final.get("decoded_active") == 0 and final.get("played_active") == 0,
                "nonzero decoded or played audio during silence")
    else:
        require(len(input_starts) == 1, "synthetic question not started")
        require(bool(users), "no completed user transcript")
        require(bool(assistants) and bool(outputs), "no completed spoken assistant response")
        require(final.get("played_active", 0) > 0, "no active audio reached the output sink")
        if input_starts:
            start = input_starts[0]["ms"]
            require(not [event for event in outputs + assistant_starts if event["ms"] < start],
                    "assistant responded before synthetic speech")
            require(not [event for event in metrics if event["ms"] < start and
                         event["data"].get("decoded_active", 0)], "audio before synthetic speech")
        filler = re.search(r"\b(thanks|thank you|got it|good check|i['’]ll check|"
                           r"let me check|i['’]m checking)\b", speech, re.I)
        require(filler is None, "routine filler candidate in this fixed scenario")

    if name == "recall":
        require("session" in user_text, "recall question missing from ASR")
        require(len(assistants) == 1, "recall must complete exactly one answer")
        require(not handoffs and not results, "supplied-context recall delegated work")
        require("green" in speech.lower() and "battery" in speech.lower(),
                "recall did not use both updated context facts")
    if name in ("delegation", "barge"):
        queued = selected(events, "queue_ack_sent")
        require(len(queued) == 1, "exactly one queued-work acknowledgement required")
        require("battery" in user_text and "inspect" in user_text,
                "action request missing from completed ASR")
        require(len(handoffs) == 1, "exactly one host handoff required")
        require(len(results) == 1 and final.get("result_sent") is True,
                "exactly one returned host result required")
        if handoffs:
            request = handoffs[0]["data"].get("request", "").lower()
            require("battery" in request and "inspect" in request,
                    "handoff lost the requested action or battery subject")
        if results and handoffs:
            result_at = results[0]["ms"]
            if queued:
                require(queued[0]["ms"] >= handoffs[0]["ms"],
                        "queued-work acknowledgement preceded its handoff")
                require(result_at - queued[0]["ms"] >= 3000,
                        "host waiting interval was not exercised")
            reply_ids = {event["data"]["turn"].get("id") for event in assistant_starts
                         if event["ms"] >= result_at and event["data"]["turn"].get("id")}
            after = " ".join(text_of(turn) for turn in assistants
                             if turn["data"]["turn"].get("id") in reply_ids)
            require(bool(re.search(r"\b(aa|double[ -]?a)\b", after, re.I)) and
                    "battery" in after.lower(), "answer did not relay the returned battery fact")
            if name == "delegation":
                require(not [event for event in outputs + assistant_starts
                             if event["ms"] < result_at], "speech before the working result")
                require(not [event for event in metrics if event["ms"] < result_at and
                             event["data"].get("decoded_active", 0)],
                        "audio before the working result")
                require(len(assistants) == 1, "delegation must complete exactly one answer")

    diagnostic = {}
    if name == "barge":
        require("explain" in user_text and "pendulum" in user_text and "clock" in user_text,
                "primary pendulum question missing from ASR")
        require(len(assistants) == 2,
                "barge requires the interrupted answer and result only; extra speech is filler")
        near = selected(events, "near_started")
        require(len(near) == 1, "no interruption speech after initial output")
        if near:
            require(any(entry["ms"] < near[0]["ms"] and
                        entry["data"].get("played_active", 0) > 0 for entry in metrics),
                    "no measured reply audio before interruption speech")
            require(bool(handoffs) and handoffs[0]["ms"] >= near[0]["ms"],
                    "interruption request did not reach its handoff")
        diagnostic["turn_owner"] = "native provider"
        diagnostic["provider_generation_pause"] = "unqualified"

    return {
        "case": name, "passed": not failures, "failures": failures,
        "configuration": configs[0]["data"] if configs else None,
        "user_transcripts": [text_of(turn) for turn in users],
        "assistant_transcripts": [text_of(turn) for turn in assistants],
        "handoffs": len(handoffs), "diagnostic": diagnostic,
        "finalization": [entry["data"] for entry in selected(events, "finalization")],
        "provider_close": [entry["data"] for entry in selected(events, "session_closed")],
    }


def run_driver(command, events_path, errors_path):
    """Cancel and reap the exact child; timeout never leaves a paid session running locally."""
    with events_path.open("x", encoding="utf-8") as out, errors_path.open("x") as err:
        child = subprocess.Popen(command, stdout=out, stderr=err, start_new_session=True)
        try:
            return child.wait(timeout=80)
        except (subprocess.TimeoutExpired, KeyboardInterrupt):
            child.send_signal(signal.SIGTERM)
            try:
                child.wait(timeout=5)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
            raise


def cancel(signum, frame):
    raise KeyboardInterrupt


def run(args):
    if not args.allow_live:
        raise ValueError("run requires --allow-live: real credentials, network and provider charges")
    fixtures = validate_fixtures(args.fixtures)
    driver = args.driver.resolve(strict=True)
    config = args.config.resolve(strict=True)
    state = args.state_root.resolve(strict=True)
    if not config.is_file() or not state.is_dir():
        raise ValueError("configuration file and credential state directory are required")
    args.output.mkdir(mode=0o700, parents=True, exist_ok=False)
    cases = [args.case] if args.case else list(CASES)
    report = {
        "schema": 1, "started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "driver_sha256": digest(driver), "evaluator_sha256": digest(Path(__file__)),
        "fixtures": fixtures, "selected_cases": cases,
        "call_budget": len(cases), "per_call_local_timeout_seconds": 80,
        "automatic_retries": 0, "limitations": LIMITATIONS, "results": [], "complete": False,
    }
    report_path = args.output / "report.json"
    write_json(report_path, report)
    interrupted = False
    for name in cases:
        events_path = args.output / (name + ".jsonl")
        errors_path = args.output / (name + ".stderr")
        source = "-" if name == "silence" else str((args.fixtures / (name + ".pcm")).resolve())
        near = str((args.fixtures / "delegation.pcm").resolve()) if name == "barge" else "-"
        command = [str(driver), "--allow-live", str(config), str(state), args.provider,
                   name, source, near, str((args.output / (name + "-host")).resolve())]
        print(f"voiceeval: {name} (one call, no retry)", flush=True)
        try:
            returncode = run_driver(command, events_path, errors_path)
            result = assess(name, read_events(events_path), returncode)
        except (OSError, ValueError, subprocess.TimeoutExpired, KeyboardInterrupt) as error:
            interrupted = isinstance(error, KeyboardInterrupt)
            result = {"case": name, "passed": False,
                      "failures": [type(error).__name__ + ": " + str(error)]}
        report["results"].append(result)
        write_json(report_path, report)
        print(f"voiceeval: {name}: {'PASS' if result['passed'] else 'FAIL'}", flush=True)
        if interrupted:
            break
    report["complete"] = len(report["results"]) == len(cases) and not interrupted
    report["passed_behavior_checks"] = report["complete"] and all(
        result["passed"] for result in report["results"])
    report["ended_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    write_json(report_path, report)
    print(f"voiceeval: evidence retained in {args.output}; review limitations in report.json")
    return 0 if report["passed_behavior_checks"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    prep = sub.add_parser("prepare", help="create offline synthetic fixtures; no provider call")
    prep.add_argument("directory", type=Path)
    live = sub.add_parser("run", help="four bounded native calls; charges require explicit opt-in")
    live.add_argument("--allow-live", action="store_true")
    live.add_argument("--driver", type=Path, default=Path("build/voice-eval-driver"))
    live.add_argument("--config", type=Path, required=True)
    live.add_argument("--state-root", type=Path, required=True)
    live.add_argument("--provider", default="-", help="named provider; default uses audio configuration")
    live.add_argument("--fixtures", type=Path, required=True)
    live.add_argument("--output", type=Path, required=True, help="new private evidence directory")
    live.add_argument("--case", choices=CASES, help="run one case instead of all four")
    owner = sub.add_parser("owner", help="one full CLI replay with a synthetic working service")
    owner.add_argument("--allow-live", action="store_true")
    owner.add_argument("--driver", type=Path, default=Path("build/voice-eval-driver"))
    owner.add_argument("--reader", type=Path, default=Path("tests/test_store"))
    owner.add_argument("--config", type=Path, required=True)
    owner.add_argument("--provider", default="-")
    owner.add_argument("--case", choices=("delegation", "barge", "idle"), default="delegation",
                       help="resident-only barge/idle cases check interruption or a 35-second idle prefix")
    owner.add_argument("--state-root", type=Path,
                       help="stored-login credentials; adds a fresh synthetic session, no copying")
    owner.add_argument("--fixtures", type=Path, required=True)
    owner.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    os.umask(0o077)
    signal.signal(signal.SIGTERM, cancel)
    try:
        if args.command == "prepare":
            prepare(args.directory)
            print(f"voiceeval: synthetic fixtures written to {args.directory}")
            return 0
        if args.command == "owner":
            import voice_owner_eval

            return voice_owner_eval.run(args)
        return run(args)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"voiceeval: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
