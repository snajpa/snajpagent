#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""One opt-in full CLI voice replay with a deterministic working HTTP service."""

import array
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
PENDING = "The synthetic Copper Otter battery inspection is pending. No result yet."
IDLE_SECONDS = 35
CLOCK_ANSWER = (
    "A pendulum clock stores energy in a raised weight or a wound spring. A gear train carries "
    "this energy to an escapement. On each swing, the escapement lets a tooth advance and gives "
    "the pendulum a small impulse. The pendulum sets the beat. The gears turn those beats into "
    "movement of the hands. The impulses replace energy lost to friction."
)


def pcm_values(raw):
    if len(raw) % 2:
        raise ValueError("evaluation PCM must contain complete signed 16-bit samples")
    samples = array.array("h")
    samples.frombytes(raw)
    if sys.byteorder != "little":
        samples.byteswap()
    return samples


def quiet_pcm(raw):
    samples = pcm_values(raw)
    for i, value in enumerate(samples):
        samples[i] = int(value / 128)
    if sys.byteorder != "little":
        samples.byteswap()
    return samples.tobytes()


def forwarded_text(request):
    sources = [item.get("content", "") for item in request.get("input", [])
               if item.get("role") == "user" and isinstance(item.get("content"), str) and
               item["content"].startswith("Spoken-source text ")]
    if not sources:
        raise ValueError("synthetic working request has no identified spoken source")
    source, separator, paraphrase = sources[-1].partition("\n\nVoice-model paraphrase")
    if not separator or ":\n" not in source or ":\n" not in paraphrase:
        raise ValueError("synthetic working request lost its source/paraphrase framing")
    return source.split(":\n", 1)[1], paraphrase.split(":\n", 1)[1]


def fixture_answer(request, sequence, case):
    if sequence == 1 or case == "idle":
        return PENDING
    if case == "barge":
        # Inspect the latest source, not a subject mentioned in older history or a paraphrase.
        text = forwarded_text(request)[0].lower()
        if all(word in text for word in ("pendulum", "clock")):
            return CLOCK_ANSWER
        if not all(word in text for word in ("inspect", "files", "battery")):
            raise ValueError("unexpected synthetic working request in barge evaluation")
    return ANSWER


def resident_events(output, complete=True):
    path = output / "resident-events.jsonl"
    if not complete and not path.exists():
        return []
    lines = path.read_bytes().splitlines(keepends=True)
    if complete and lines and not lines[-1].endswith(b"\n"):
        raise ValueError("resident evaluation trace ended in a partial event")
    events = [json.loads(line) for line in lines if line.endswith(b"\n")]
    if not all(isinstance(event, dict) for event in events):
        raise ValueError("resident evaluation trace contains an invalid event")
    return events


def inject_barge(output, events, quiet):
    starts = [e for e in events if e.get("kind") == "output_started"]
    captures = [e for e in events if e.get("kind") == "capture"]
    if not starts or not captures:
        return None
    item = starts[0]["item_id"]
    if any(e.get("kind") == "output_delivered" and e.get("item_id") == item for e in events):
        raise ValueError("first answer ended before the barge stimulus could be placed")
    observed = max(e["position"] + e["frames"] for e in captures)
    first = ((observed + 24000 + 479) // 480) * 480
    path = output / "input.pcm"
    if first * 2 < (output / "first-input.pcm").stat().st_size or \
            first * 2 + len(quiet) > path.stat().st_size:
        raise ValueError("barge stimulus falls outside the prepared future source")
    fd = os.open(path, os.O_WRONLY)
    try:
        if os.pwrite(fd, quiet, first * 2) != len(quiet):
            raise OSError("barge stimulus write was incomplete")
        os.fsync(fd)
    finally:
        os.close(fd)
    injection = {"first_frame": first, "through_frame": first + len(quiet) // 2,
                 "observed_capture_head": observed, "output_id": item,
                 "at": datetime.now(timezone.utc).isoformat()}
    voice_eval.write_json(output / "injection.json", injection)
    return injection


def fresh_journal(state, session_id, previous):
    if not re.fullmatch(r"[a-f0-9]{32}", session_id) or session_id in previous:
        raise ValueError("owner evaluation requires a fresh synthetic session")
    return state / "sessions" / session_id / "journal.bin"


def configuration(path, provider, port):
    source = configparser.ConfigParser(interpolation=None, strict=False)
    if not source.read(path):
        raise ValueError("owner evaluation configuration is unavailable")
    if provider == "-":
        provider = source.get("audio", "provider", fallback="")
    if not provider or "provider " + provider not in source:
        raise ValueError("owner evaluation needs a named audio provider")
    config = configparser.ConfigParser(interpolation=None)
    config["agent"] = {"model": "host-model", "read_agents_md": "false", "retry_auto": "false"}
    config["skills"] = {"roots": "[]"}
    config["provider owner-fixture"] = {
        "base_url": f"http://127.0.0.1:{port}/v1",
        "api_key": "${SNAG_VOICE_EVAL_WORKING_KEY}",
        "connect_timeout_ms": "1000", "idle_timeout_ms": "5000",
        "request_timeout_ms": "15000", "exact_token_count": "false",
        "native_compaction": "false", "auto_compact_input_tokens": "0",
    }
    config["audio"] = dict(source["audio"]) if "audio" in source else {}
    config["audio"]["provider"] = provider
    recognizer = config["audio"].get("transcription_provider", "").strip()
    for selected_name in dict.fromkeys([provider] + ([recognizer] if recognizer else [])):
        if selected_name == "owner-fixture":
            raise ValueError("owner-fixture is reserved for the synthetic working service")
        section = "provider " + selected_name
        if section not in source:
            raise ValueError("owner evaluation recognition provider is not configured")
        selected = dict(source[section])
        auth = selected.get("auth", "api_key")
        if auth not in ("api_key", "chatgpt", "codex_token", "meta"):
            raise ValueError("owner evaluation provider authentication is unsupported")
        key = selected.get("api_key", "").strip()
        if auth == "api_key" or key:
            if not key or key.startswith(('"', "'")):
                raise ValueError("owner evaluation needs an environment or file key reference")
            if not re.fullmatch(r"\$\{[A-Za-z_][A-Za-z0-9_]*\}", key):
                selected["api_key"] = str((path.parent / Path(key).expanduser()).resolve(strict=True))
        # Stored authentication and route identity belong to the configured name.
        config[section] = selected
    if config["audio"].get("conversation_model", ""):
        assets = Path(os.path.expandvars(config["audio"].get("voice_assets", ""))).expanduser()
        if not assets.is_absolute() or not (assets / "manifest.json").is_file():
            raise ValueError("resident owner evaluation needs an absolute prepared voice_assets path")
        config["audio"]["voice_assets"] = str(assets.resolve(strict=True))
    config["ui"] = {"typing_pause_ms": "50", "color": "never"}
    return config


def work_requests(events):
    tools = {e.get("call_id"): e.get("tool") for e in events
             if e.get("operation") == "interface_tool_started"}
    return [e for e in events if e.get("operation") == "working_request" and
            tools.get(e.get("source", {}).get("call_id"), "submit_input") == "submit_input"]


def assess(records, requests, exit_code, output_bytes, active_frames):
    events = [row["data"]["event"] for row in records if row["type"] == "voice_event"]
    handoffs = work_requests(events)
    results = [e for e in events if e.get("type") == "voice_result"]
    assistants = [e.get("text", "") for e in events
                  if e.get("type") == "voice_transcript" and e.get("speaker") == "assistant"]
    turns = [r for r in records if r["type"] == "response_started"]
    failures = []
    if exit_code != 0:
        failures.append("owned CLI did not exit successfully")
    if len(handoffs) != 1:
        failures.append("expected one voice work request")
    if any(e.get("tool") == "interrupt_turn" for e in events):
        failures.append("voice requested an unasked working interruption")
    if len(requests) != 2 or len(turns) != 2:
        failures.append("voice request did not dispatch exactly one real working HTTP turn")
    call = handoffs[0].get("source", {}).get("call_id") if len(handoffs) == 1 else None
    matched = [e for e in results if call and e.get("call_id") == call and
               e.get("status") == "completed" and "CR2032" in e.get("text", "")]
    if not matched:
        failures.append("correlated working result was not returned to voice")
    result_index = events.index(matched[0]) if matched else len(events)
    if any(e.get("type") == "voice_transcript" and e.get("speaker") == "assistant" and
           e.get("text", "").strip() for e in events[:result_index]):
        failures.append("voice spoke before the correlated working result")
    if not any(e.get("type") == "voice_transcript" and e.get("speaker") == "assistant" and
               re.search(r"\bc\s*r[\s-]*(2032|twenty[\s-]+thirty[\s-]+two|"
                         r"two[\s-]+zero[\s-]+three[\s-]+two)\b",
                         e.get("text", ""), re.IGNORECASE)
               for e in events[result_index + 1:]):
        failures.append("voice did not report the returned battery fact")
    request = handoffs[0].get("source", {}).get("request", "").lower() if handoffs else ""
    if not re.search(r"\bcopper\s+otter\b", request) or "battery" not in request:
        failures.append("delegation did not preserve the synthetic requested subject")
    recognized = [e.get("text", "").lower() for e in events
                  if e.get("type") == "voice_transcript" and e.get("speaker") == "user"]
    if len(recognized) != 1 or not re.search(r"\bcopper\s+otter\b", recognized[0]) or \
            "battery" not in recognized[0]:
        failures.append("recognition did not preserve the synthetic requested subject")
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


def assess_barge(records, requests, exit_code):
    events = [row["data"]["event"] for row in records if row["type"] == "voice_event"]
    users = [e for e in events if e.get("type") == "voice_transcript" and
             e.get("speaker") == "user"]
    handoffs = work_requests(events)
    failures = []
    if exit_code != 0:
        failures.append("owned CLI did not exit successfully")
    if len(users) != 2 or not all(word in users[0].get("text", "").lower()
                                  for word in ("pendulum", "clock")) or not all(
            word in users[-1].get("text", "").lower() for word in ("inspect", "files", "battery")):
        failures.append("expected the two complete synthetic spoken requests")
    by_input = {u.get("item_id"): u.get("text") for u in users}
    if len(by_input) != 2 or not all(isinstance(item, str) and item for item in by_input):
        failures.append("spoken requests lack distinct source identities")
    if any(h.get("source", {}).get("input_id") not in by_input or
           h["source"].get("transcript") != by_input[h["source"]["input_id"]] for h in handoffs):
        failures.append("handoff did not retain its identified spoken source")
    ids = [h.get("source", {}).get("input_id") for h in handoffs]
    calls = [h.get("source", {}).get("call_id") for h in handoffs]
    if not all(isinstance(call, str) and call for call in calls) or len(calls) != len(set(calls)):
        failures.append("handoffs lack distinct call identities")
    if len(ids) != len(set(ids)):
        failures.append("a spoken request was delegated more than once")
    inspection = [h for h in handoffs if users and
                  h.get("source", {}).get("input_id") == users[-1].get("item_id")]
    subject = " ".join(inspection[0]["source"].get(key, "") for key in
                       ("transcript", "request")).lower() if len(inspection) == 1 else ""
    if not all(word in subject for word in ("copper", "otter", "battery")):
        failures.append("quiet request did not delegate the complete inspection subject")
    turns = sum(row["type"] == "response_started" for row in records)
    if len(requests) != 1 + len(handoffs) or turns != len(requests):
        failures.append("working HTTP turns do not match the fresh handoffs")
    for handoff, request in zip(handoffs, requests[1:]):
        try:
            spoken, paraphrase = forwarded_text(request.get("request", {}))
        except ValueError:
            failures.append("working HTTP request lost its spoken-source framing")
            continue
        if spoken != handoff["source"].get("transcript") or \
                paraphrase != handoff["source"].get("request"):
            failures.append("working HTTP request changed the original ASR or derived paraphrase")
    pending = set()
    inspection_call = inspection[0]["source"].get("call_id") if len(inspection) == 1 else None
    result_index = None
    for index, event in enumerate(events):
        if event.get("operation") == "working_request" and \
                event.get("source", {}).get("call_id") in calls:
            pending.add(event.get("source", {}).get("call_id"))
        if event.get("type") == "voice_result" and event.get("status") == "completed":
            pending.discard(event.get("call_id"))
            if inspection_call and event.get("call_id") == inspection_call and \
                    "CR2032" in event.get("text", ""):
                result_index = index
        if pending and event.get("type") == "voice_transcript" and \
                event.get("speaker") == "assistant" and event.get("text", "").strip():
            failures.append("voice spoke while a delegated result was still pending")
    if result_index is None or not any(
            e.get("type") == "voice_transcript" and e.get("speaker") == "assistant" and
            re.search(r"\bc\s*r[\s-]*(2032|twenty[\s-]+thirty[\s-]+two|"
                      r"two[\s-]+zero[\s-]+three[\s-]+two)\b", e.get("text", ""), re.IGNORECASE)
            for e in events[result_index + 1:]):
        failures.append("voice did not report the correlated inspection result")
    if pending or any(e.get("tool") == "interrupt_turn" for e in events):
        failures.append("unresolved or unrequested working control")
    if sum(e.get("type") == "voice_started" for e in events) != 1:
        failures.append("expected one voice session without renewal")
    return {"passed": not failures, "failures": failures, "handoffs": len(handoffs),
            "working_http_requests": len(requests), "working_turns": turns,
            "final_user_transcripts": users, "recognition_text_matches_fixture": len(users) == 2 and
            users[-1].get("text") == voice_eval.PROMPTS["delegation"]}


def assess_idle(records, requests, exit_code, trace):
    """Fixed pending-status case; preserve raw recognition and any delegated source."""
    events = [row["data"]["event"] for row in records if row["type"] == "voice_event"]
    users = [e for e in events if e.get("type") == "voice_transcript" and
             e.get("speaker") == "user"]
    assistants = [e.get("text", "") for e in events if e.get("type") == "voice_transcript" and
                  e.get("speaker") == "assistant"]
    handoffs = work_requests(events)
    turns = sum(row["type"] == "response_started" for row in records)
    failures = []
    if exit_code != 0:
        failures.append("owned CLI did not exit successfully")
    recognized = users[0].get("text", "") if len(users) == 1 else ""
    words = re.sub(r"[^a-z\s]", "", recognized.lower()).split()
    if words not in (["what", "are", "we", "doing", "in", "this", "session"],
                     ["whats", "the", "status"], ["what", "is", "the", "status"]):
        failures.append("expected one complete status question")
    identity = users[0].get("item_id") if len(users) == 1 else None
    if not isinstance(identity, str) or not identity:
        failures.append("status question lacks a source identity")
    if len(assistants) != 1 or not re.search(r"\bpending\b", assistants[0], re.I) or \
            re.search(r"\b(not|no longer)\s+pending\b", assistants[0], re.I) or \
            re.search(r"\bc\s*r[\s-]*(2032|twenty[\s-]+thirty[\s-]+two|"
                      r"two[\s-]+zero[\s-]+three[\s-]+two)\b", assistants[0], re.I):
        failures.append("expected one pending-status reply, without an invented battery result")
    if len(handoffs) > 1 or len(requests) != 1 + len(handoffs) or turns != len(requests):
        failures.append("working turns do not match the single fresh status source")
    for handoff, request in zip(handoffs, requests[1:]):
        source = handoff.get("source", {})
        try:
            spoken, paraphrase = forwarded_text(request.get("request", {}))
        except ValueError:
            failures.append("status handoff lost its source/paraphrase framing")
            continue
        if source.get("input_id") != identity or source.get("transcript") != recognized or \
                spoken != recognized or paraphrase != source.get("request"):
            failures.append("status handoff changed or guessed its spoken source")
        call = source.get("call_id")
        results = [e for e in events[events.index(handoff) + 1:]
                   if call and e.get("type") == "voice_result" and
                   e.get("call_id") == call and e.get("status") == "completed"]
        if not results or not re.search(r"\bpending\b", results[-1].get("text", ""), re.I):
            failures.append("delegated status did not receive its correlated pending result")
        elif any(e.get("type") == "voice_transcript" and e.get("speaker") == "assistant"
                 for e in events[:events.index(results[-1])]):
            failures.append("voice replied before the delegated status result")
    if any(e.get("tool") in ("interrupt_turn", "cancel_queued_input") for e in events):
        failures.append("status question caused unasked working control")
    captures = [e for e in trace if e.get("kind") == "capture"]
    starts = [e for e in trace if e.get("kind") == "asr_started"]
    current = [e for e in trace if e.get("kind") == "recognition" and e.get("current") and
               e.get("status") == 0 and e.get("text", "").strip()]
    start = captures[0].get("time_ms") if captures else None
    boundary = start + IDLE_SECONDS * 1000 if isinstance(start, int) else None
    if boundary is None or not starts or not current or any(
            e.get("time_ms", 0) < boundary for e in trace
            if e.get("kind") in ("asr_started", "synthesis_started")):
        failures.append("missing capture/recognition or input/output before the idle interval ended")
    if not starts or starts[0].get("first_sample") != 0 or not current or any(
            e.get("first_sample") != 0 for e in current) or \
            current[-1].get("through_sample", 0) <= IDLE_SECONDS * 16000:
        failures.append("recognition did not retain the complete idle-prefixed source")
    if current and current[-1].get("text") != recognized:
        failures.append("published status source differs from the current recognition")
    if sum(e.get("type") == "voice_started" for e in events) != 1:
        failures.append("expected one voice session without renewal")
    return {"passed": not failures, "failures": failures, "handoffs": len(handoffs),
            "working_http_requests": len(requests), "working_turns": turns,
            "final_user_transcripts": users, "assistant_transcripts": assistants,
            "recognition_jobs": len(starts), "recognition_source": current,
            "recognition_text_matches_fixture": recognized == voice_eval.PROMPTS["recall"]}


def resident_media(output):
    events = resident_events(output)
    generated = [e for e in events if e.get("kind") == "synthesized"]
    delivered = [e for e in events if e.get("kind") == "output_delivered"]
    exits = [e for e in events if e.get("kind") == "owner_exit"]
    failures = []
    if len(exits) != 1 or exits[0].get("status") != 0:
        failures.append("resident owner did not finish cleanly")
    if any(e.get("kind") in ("output_paused", "output_discarded") for e in events):
        failures.append("uninterrupted work result was paused or discarded")
    if len(generated) != 1 or len(delivered) != 1:
        failures.append("expected one complete generated and delivered result")
    frames = 0
    if len(generated) == 1 and len(delivered) == 1:
        item = generated[0].get("item_id", "")
        frames = generated[0].get("frames", 0)
        if not isinstance(item, str) or not re.fullmatch(r"resident-output-[0-9]+", item):
            failures.append("invalid resident output identity")
        elif type(frames) is not int or frames <= 0 or delivered[0].get("item_id") != item or \
                delivered[0].get("frames") != frames:
            failures.append("generated and delivered result boundaries differ")
        else:
            path = output / (item + ".pcm")
            if path.is_symlink():
                raise ValueError("resident output must be a regular owned file")
            pcm = path.read_bytes()
            rendered = (output / "rendered.pcm").read_bytes()
            at = rendered.find(pcm) if pcm else -1
            if len(pcm) != frames * 2 or at < 0 or at % 2 or any(rendered[:at]) or \
                    any(rendered[at + len(pcm):]):
                failures.append("complete result PCM did not reach the backend exactly once")
    return {"passed": not failures, "failures": failures, "generated_frames": frames,
            "completed_voice_decisions": sum(e.get("kind") == "voice_decision" for e in events),
            "recognition_jobs": sum(e.get("kind") == "asr_started" for e in events)}


def barge_media(output):
    events = resident_events(output)
    injection = json.loads((output / "injection.json").read_text())
    first = (output / "first-input.pcm").read_bytes()
    quiet = (output / "quiet-input.pcm").read_bytes()
    supplied = (output / "input.pcm").read_bytes()
    near_raw = (output / "rendered.pcm.near").read_bytes()
    microphone = pcm_values((output / "rendered.pcm.microphone").read_bytes())
    rendered = (output / "rendered.pcm").read_bytes()
    near, playback = pcm_values(near_raw), pcm_values(rendered)
    begin, end = injection["first_frame"], injection["through_frame"]
    if type(begin) is not int or type(end) is not int or begin * 2 < len(first) or \
            end <= begin or end * 2 > len(supplied) or (end - begin) * 2 != len(quiet):
        raise ValueError("invalid barge source interval")
    expected = bytearray(len(supplied))
    expected[:len(first)] = first
    expected[begin * 2:end * 2] = quiet
    failures = []
    if bytes(expected) != supplied or not any(first) or not any(quiet):
        failures.append("prepared source differs from the two synthetic inputs")
    offset = near_raw.find(first) if first else -1
    if offset < 0 or offset % 2 or any(near_raw[:offset]) or \
            near_raw[offset:] != supplied[:len(near_raw) - offset]:
        failures.append("captured near source is not bit-exact after initial muted callbacks")
        offset = 0
    if len(near) != len(playback) or len(near) != len(microphone):
        raise ValueError("barge callback traces have different lengths")
    feedback_errors = clipped = 0
    for i, value in enumerate(near):
        mixed = value + (int(playback[i - 1440] / 2) if i >= 1440 else 0)
        clipped += not -32768 <= mixed <= 32767
        feedback_errors += microphone[i] != max(-32768, min(32767, mixed))
    if feedback_errors or clipped:
        failures.append("feedback does not match the unclipped rendered 60 ms/half-scale path")
    a, b = begin + offset // 2, end + offset // 2
    if b > len(near):
        failures.append("quiet source was not captured completely")
    overlap = [i for i in range(a, min(b, len(near))) if near[i] and playback[i]]
    if not overlap:
        failures.append("nonzero synthetic speech did not overlap rendered speech")

    pcm = {}

    def samples(item):
        if not isinstance(item, str) or not re.fullmatch(r"resident-output-[0-9]+", item):
            raise ValueError("invalid resident output identity")
        if item not in pcm:
            path = output / (item + ".pcm")
            if path.is_symlink():
                raise ValueError("resident output must be a regular owned file")
            pcm[item] = path.read_bytes()
            if len(pcm[item]) % 2:
                raise ValueError("retained output ends in a partial PCM sample")
        return pcm[item]

    pieces, decisions, resolutions, pauses = [], [], [], []
    starts = [e.get("item_id") for e in events if e.get("kind") == "output_started"]
    if len(starts) != 2 or len(set(starts)) != 2 or starts[0] != injection.get("output_id"):
        failures.append("expected the initial answer and one replacement result, without extra speech")
    emitted = {}
    active = pending = None
    for event in events:
        kind = event.get("kind")
        if kind == "voice_decision" and event.get("status") == 0 and event.get("current"):
            for item in event.get("items", []):
                if item.get("kind") == "assistant":
                    decision = json.loads(item.get("text", "{}"))
                    disposition = decision.get("playback", {})
                    if disposition.get("action") in ("resume", "discard"):
                        decisions.append((disposition.get("action"), disposition.get("item_id")))
        if kind == "output_started":
            if pending:
                failures.append("new output overtook an unresolved paused answer")
            active = event.get("item_id")
        if kind in ("output_resumed", "output_discarded"):
            action = "resume" if kind == "output_resumed" else "discard"
            item = event.get("item_id")
            pair = (action, item)
            if pair not in decisions or item != active or pending and item != pending:
                failures.append("output disposition lacks a prior current same-ID model decision")
            else:
                decisions.remove(pair)
            resolutions.append({"action": action, "item_id": item})
            pending = None
        if kind not in ("output_paused", "output_discarded", "output_delivered"):
            continue
        item = active if kind == "output_paused" else event.get("item_id")
        count = event.get("frames") if kind == "output_delivered" else \
            event.get("device_delivered_frames")
        data = samples(item)
        previous = emitted.get(item, 0)
        if type(count) is not int or count < previous or count * 2 > len(data):
            raise ValueError("invalid resident delivery cursor")
        if kind == "output_paused":
            if pending:
                failures.append("paused output was paused again before disposition")
            pending = item
            pauses.append({"item_id": item, "frames": count})
            if not any(data[count * 2:]):
                failures.append("pause did not retain any unheard speech")
        elif kind == "output_delivered":
            if pending or count * 2 != len(data):
                failures.append("output completed with unresolved or missing retained media")
        elif event.get("generated_frames") != len(data) // 2:
            failures.append("discarded output does not match its retained stream")
        if count > previous:
            pieces.append((item, previous, count))
        emitted[item] = count
    if len(pauses) != 1 or pauses[0]["item_id"] != injection.get("output_id") or pending:
        failures.append("expected one resolved genuine interruption of the first answer")
    if not any(e.get("kind") == "output_delivered" and
               e.get("item_id") != injection.get("output_id") for e in events):
        failures.append("no complete replacement result was delivered")
    exits = [e for e in events if e.get("kind") == "owner_exit"]
    if len(exits) != 1 or exits[0].get("status") != 0:
        failures.append("resident owner did not finish cleanly")
    cursor, segments = 0, []
    for item, first_frame, last_frame in pieces:
        part = samples(item)[first_frame * 2:last_frame * 2]
        at = rendered.find(part, cursor)
        if at < 0 or at % 2 or any(rendered[cursor:at]):
            failures.append("retained PCM was lost, repeated or separated by an internal gap")
            break
        segments.append({"item_id": item, "source_frames": [first_frame, last_frame],
                         "backend_frames": [at // 2, (at + len(part)) // 2]})
        cursor = at + len(part)
    if any(rendered[cursor:]):
        failures.append("unaccounted audio followed the intended output")
    return {"passed": not failures, "failures": failures, "initial_muted_frames": offset // 2,
            "quiet_source_frames": [a, b], "nonzero_overlap_samples": len(overlap),
            "overlap_span_frames": [overlap[0], overlap[-1] + 1] if overlap else None,
            "feedback_errors": feedback_errors, "clipped_samples": clipped,
            "pauses": pauses, "dispositions": resolutions, "segments": segments,
            "completed_voice_decisions": sum(e.get("kind") == "voice_decision" for e in events),
            "recognition_jobs": sum(e.get("kind") == "asr_started" for e in events)}


def run(args):
    if not args.allow_live:
        raise ValueError("owner evaluation requires --allow-live")
    case = getattr(args, "case", "delegation")
    if case not in ("delegation", "barge", "idle"):
        raise ValueError("unknown owner evaluation case")
    voice_eval.validate_fixtures(args.fixtures)
    driver = args.driver.resolve(strict=True)
    reader = args.reader.resolve(strict=True)
    source = args.config.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(mode=0o700, parents=True, exist_ok=False)
    auth_root = getattr(args, "state_root", None)
    state = auth_root.resolve(strict=True) if auth_root else output / "state"
    if not auth_root:
        state.mkdir(mode=0o700)
    if not state.is_dir():
        raise ValueError("owner evaluation state root is not a directory")
    sessions = state / "sessions"
    previous = {p.name for p in sessions.iterdir()} if sessions.is_dir() else set()
    session_ids = set()
    home = output / "home"
    home.mkdir(mode=0o700)
    # Pin both consumers before launch; another build may remove test executables.
    binary = output / "voice-eval-driver"
    shutil.copy2(driver, binary)
    shutil.copy2(reader, output / "history-reader")
    store_history.READER = output / "history-reader"
    pcm = output / "input.pcm"
    silence = IDLE_SECONDS if case == "idle" else 1
    sentence = "recall" if case == "idle" else case
    first = bytes(silence * 48000) + (args.fixtures / (sentence + ".pcm")).read_bytes()
    quiet = None
    injection = None
    if case == "barge":
        quiet = quiet_pcm((args.fixtures / "delegation.pcm").read_bytes())
        if not any(quiet) or len(first) + len(quiet) > 75 * 48000:
            raise ValueError("barge fixtures do not fit the bounded replay")
        (output / "first-input.pcm").write_bytes(first)
        (output / "quiet-input.pcm").write_bytes(quiet)
        pcm.write_bytes(first + bytes(75 * 48000 - len(first)))
    else:
        pcm.write_bytes(first)
    provider = harness.FakeResponses(credential="synthetic-working-fixture-key")
    requests = []

    def reply(handler, request, sequence):
        session_id = handler.headers.get("session_id", "")
        fresh_journal(state, session_id, previous)
        session_ids.add(session_id)
        if len(session_ids) != 1:
            raise ValueError("owner evaluation changed the synthetic session")
        requests.append({"sequence": sequence, "monotonic_ns": time.monotonic_ns(),
                         "request": request})
        text = fixture_answer(request, len(requests), case)
        time.sleep(.25)
        provider.reply(handler, provider.response_body(sequence, text).encode(), close_header=True)

    provider.runtime_handler = reply
    child = None
    children = None
    resident = False
    master = slave = -1
    report = {
        "schema": 1, "case": "owner" if case == "delegation" else "owner-" + case,
        "started_utc": datetime.now(timezone.utc).isoformat(),
        "driver_sha256": voice_eval.digest(binary), "input_sha256": voice_eval.digest(pcm),
        "planned_voice_connections": 1, "diagnostic_retries": 0,
        "production_retry_policy": "retained; multiple connections fail the case",
        "limitations": ["Physical audio is replaced by paced files; no hardware is opened.",
                        "The real working HTTP turn returns synthetic text and executes no tools.",
                        "Rendered byte counts do not prove spoken content or physical audibility.",
                        "Provider recognition and exact playback position remain provider-dependent."],
    }
    if case == "barge":
        report["initial_input_sha256"] = report["input_sha256"]
        report["quiet_input_sha256"] = voice_eval.digest(output / "quiet-input.pcm")
        report["quiet_fixture_divisor"] = 128
        report["observation_seconds"] = 60
        report["local_stop_conditions"] = {"completed_voice_decisions": 8, "recognition_jobs": 4}
        report["limitations"].append(
            "Stop counters are observed locally; another request may already be in flight.")
    if case == "idle":
        report["idle_prefix_seconds"] = IDLE_SECONDS
        report["observation_seconds"] = IDLE_SECONDS + 35
        report["local_stop_conditions"] = {"completed_voice_decisions": 8, "recognition_jobs": 4}
        report["limitations"].extend([
            "The idle prefix is digital silence, not a physical-room or noise qualification.",
            "Stop counters are observed locally; another request may already be in flight."])
    voice_eval.write_json(output / "report.json", report)
    try:
        config = configuration(source, args.provider, provider.port)
        if not auth_root and any(config[s].get("auth", "api_key") != "api_key"
                                 for s in config.sections() if s.startswith("provider ")):
            raise ValueError("stored login requires --state-root; credentials are never copied")
        resident = bool(config["audio"].get("conversation_model", ""))
        if case in ("barge", "idle") and not resident:
            raise ValueError("owner " + case + " evaluation requires a resident conversation profile")
        report["voice_runtime"] = "resident" if resident else "native"
        report["uses_supplied_credential_root"] = bool(auth_root)
        if resident:
            report["planned_voice_sessions"] = report.pop("planned_voice_connections")
            report["limitations"].append(
                "RTC-only counters in media_metrics are unused; resident_media checks file delivery.")
        report["limitations"].append(
            "Stored-login evaluation adds one fresh synthetic journal to the supplied state root; "
            "existing conversation journals are not loaded.")
        config_path = output / "config.ini"
        with config_path.open("x") as stream:
            config.write(stream)
        env = dict(os.environ, HOME=str(home), TERM="xterm-256color",
                   SNAG_VOICE_EVAL_OWNER="allow-live",
                   SNAG_VOICE_EVAL_BACKEND="1",
                   SNAG_VOICE_EVAL_INPUT=str(pcm), SNAG_VOICE_EVAL_OUTPUT=str(output / "rendered.pcm"),
                   SNAG_VOICE_EVAL_UPLINK=str(output / "uplink.pcm"),
                   SNAG_VOICE_EVAL_WORKING_KEY="synthetic-working-fixture-key")
        for name in list(env):
            if name.startswith("SNAG_TEST_RESIDENT_") or name in (
                    "SNAJPAGENT_DOTDIR", "SNAJPAGENT_TEST_OPENAI_BASE",
                    "SNAG_VOICE_EVAL_CAPTURE_OVERRUN", "SNAG_VOICE_EVAL_SLOW_CAPTURE",
                    "SNAG_VOICE_EVAL_ECHO", "SNAG_RESIDENT_INPUT_MANIFEST", "SNAG_RESIDENT_OUTPUT"):
                env.pop(name, None)
        if resident:
            env["SNAG_RESIDENT_OUTPUT"] = str(output)
        if case == "barge":
            env["SNAG_VOICE_EVAL_ECHO"] = "1"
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
                nonlocal injection
                end = time.monotonic() + seconds
                while child.poll() is None and time.monotonic() < end:
                    if provider.failure:
                        raise RuntimeError("synthetic working service rejected the session")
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
                    if case in ("barge", "idle"):
                        trace = resident_events(output, complete=False)
                        if any(e.get("kind") == "owner_exit" and e.get("status") for e in trace):
                            raise RuntimeError("resident owner failed; see retained trace")
                        if sum(e.get("kind") == "voice_decision" for e in trace) >= 8 or \
                                sum(e.get("kind") == "asr_started" for e in trace) >= 4:
                            raise RuntimeError("owner evaluation request observation budget exhausted")
                        if case == "barge" and injection is None:
                            injection = inject_barge(output, trace, quiet)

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
            pump(60 if case == "barge" else IDLE_SECONDS + 35 if case == "idle" else 35)
            os.write(master, b"/voice off\r")
            pump(3)
            os.write(master, b"/exit\r")
            pump(8)
            if child.poll() is None:
                raise RuntimeError("owned CLI did not exit after the bounded replay")
    except (OSError, ValueError, RuntimeError, KeyboardInterrupt) as error:
        report["runner_failure"] = type(error).__name__ + ": " + str(error)
    finally:
        if children is not None:
            children.remember()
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
        report["input_sha256"] = voice_eval.digest(pcm)
        if case == "barge":
            report["injection"] = injection
        voice_eval.write_json(output / "working-requests.json", requests)
        try:
            session_id = next(iter(session_ids)) if len(session_ids) == 1 else None
            report["synthetic_session_id"] = session_id
            journal = fresh_journal(state, session_id, previous) if session_id else None
            records = store_history.read_events(journal) if journal else []
            voice_eval.write_json(output / "events.json", records)
            rendered = output / "rendered.pcm"
            active_frames = 0
            if rendered.exists():
                with rendered.open("rb") as stream:
                    for block in iter(lambda: stream.read(65536), b""):
                        active_frames += sum(abs(sample[0]) > 64
                                             for sample in struct.iter_unpack("<h", block))
            if case == "barge":
                report.update(assess_barge(records, requests, report["exit_code"]))
                report["resident_media"] = barge_media(output)
                report["passed"] = report["passed"] and report["resident_media"]["passed"]
            elif case == "idle":
                report.update(assess_idle(records, requests, report["exit_code"], resident_events(output)))
                report["resident_media"] = resident_media(output)
                report["passed"] = report["passed"] and report["resident_media"]["passed"]
            else:
                report.update(assess(records, requests, report["exit_code"],
                                     rendered.stat().st_size if rendered.exists() else 0,
                                     active_frames))
            if resident and case == "delegation":
                report["resident_media"] = resident_media(output)
                report["passed"] = report["passed"] and report["resident_media"]["passed"]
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
