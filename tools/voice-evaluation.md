<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Evaluate voice behavior

Run this suite before a release or substantial voice change when live-provider
calls are authorized. Choose `run` for four native protocol/media cases or `owner`
for one complete CLI replay through working-owner admission. Both use configured
providers, synthetic speech and fresh synthetic session state. Audio stays in
memory or private files; no microphone, speaker or existing conversation journal
is opened.

[Prepare](#prepare) a fresh run, choose the [protocol cases](#run-with-explicit-opt-in)
or the [application replay](#replay-through-the-complete-application-owner),
then [review the evidence](#review-evidence). For offline checks, start with the
[resident library](../native/speech/README.md#build-and-check) and
[fixture suite](../CONTRIBUTING.md#choose-a-test).

## Prepare

Build with device/RTC support and the same dependencies as the candidate:

```sh
make build/voice-eval-driver
```

The driver links the product's protocol and RTC implementation plus a test build
of the session owner. The owner constructs the startup context document, including
quoted conversation roles, and publishes synthetic working progress through its
normal background-update path. Native readiness controls when that update is sent;
the owner serializes its context frames. Work receipts and results are canned.
Working-model execution and durable admission retain separate fixture coverage.
It is development tooling, separate from the installed executable. A build with
`WITH_AUDIO_DEVICE=0` cannot run native media evaluation.

Generate speech fixtures without network access or device playback:

```sh
python3 tools/voice_eval.py prepare build/voice-eval-fixtures
```

Preparation requires installed `ffmpeg` and either macOS `say` or Linux
`espeak-ng`. It installs nothing. Keep the generated fixtures and their manifest
for matched comparisons: synthesized audio can differ across machines and
voices. The manifest records exact sentence text, PCM hashes and sizes. Input
is 24 kHz mono signed 16-bit little-endian PCM. Use only synthetic, nonprivate
speech. Generated audio stays in the local build directory.

## Run with explicit opt-in

Supply the ordinary configuration file and credential-state directory. For a
standard local configuration:

```sh
python3 tools/voice_eval.py run --allow-live \
    --config "$HOME/.snajpagent/config.ini" \
    --state-root "$HOME/.snajpagent" \
    --fixtures build/voice-eval-fixtures \
    --output build/voice-eval-run-1
```

`--provider NAME` selects a named configured provider instead of the audio
configuration's provider. The suite currently requires the native voice route;
a public Realtime provider is an explicit unsupported run, never a passing skip.
Stored login refresh follows ordinary authentication behavior. No provider keys,
SDP, complete configuration or real conversation history enter the report.

`make voiceeval VOICE_EVAL_ARGS='--allow-live ...'` builds the driver and runs the
same command. Neither the default build nor `make check`, `make releasecheck`
or help starts live calls. Offline evaluator regressions run in `make check`.
The native routing regression uses the full CLI against local HTTP fixtures. It
checks the owning session ID across automatic renewal, off/on and a new session.
Fixtures reject call creation before any media device opens. Audio-disabled
builds explicitly skip that RTC-dependent case.

Each case creates at most one call. There are no automatic retries or repeats.
Conversation observation lasts 12 seconds for silence and 35 seconds for each
spoken case. The runner gives each driver 80 seconds including connection setup,
then requests termination, waits up to five seconds and kills/reaps that child
if needed. The driver also enforces its own deadline and closes owned media and
transport. These limits bound local call duration, not a dollar amount or the
provider's remote billing lifecycle. Ctrl-C cancels the current case and records
an incomplete run. `--case silence|recall|delegation|barge` runs only one case.

## Review evidence

The output directory must be new. The runner creates it with private permissions
and retains `report.json`, selected JSONL protocol facts and stderr for each case.
Each `<case>-host` directory contains only the synthetic session records used to
construct that case's startup context. The credential-state directory supplies
authentication; its conversation journals are never loaded by the evaluator.
The report includes driver and fixture hashes, configured model/voice, scenario
failures, transcripts and known qualification gaps. The driver waits up to three
seconds for a close acknowledgement and retains any returned final usage. An
unacknowledged close stays explicit; it does not establish remote billing completion.
Startup checks require the owner-built developer document and its quoted speaker
roles. Background checks require the owner's grouped working-context packet on
the developer channel. Cancellation is checked while the owner serializes pending
context frames.
Existing results are never overwritten. A setup error, timeout, incomplete transcript or provider rejection
fails the affected case. A previous assistant answer cannot satisfy the later
handoff-result assertions.

| Case | Required behavior |
| --- | --- |
| Silence | Zero input PCM and a background update produce no user transcript, assistant response, delegation or active decoded audio. |
| Recall | The spoken session question gets one direct answer containing both new context facts, without delegation. |
| Delegation | The request to inspect project files reaches one host handoff. Voice stays silent until the host returns its synthetic result, then reports the returned battery fact. |
| Barge | A second request spoken during a reply survives ASR and delegates the complete action once. The provider owns turn-taking; the client preserves all decoded audio. Only the initial answer and returned-fact answer are allowed; intervening acknowledgements fail. |

The host first sends a queued-work acknowledgement through the product progress
path. It waits at least three seconds after that send completes before returning
a canned working-model result. The barge case sends the complete primary question
before using decoded reply audio to start the interruption clip. Startup speech
remains in the evidence and fails the silence assertions. Correlated native results can be sent before input ASR finishes. It
executes no project action and starts no helper reasoning model. The fixed scenarios also
flag a small set of routine filler phrases for review. Those checks are test
assertions; they do not filter production speech or establish general linguistic
compliance. Inspect transcripts when a semantic assertion fails before deciding
whether the product or the assertion needs correction. Retain the failed run.

`passed_behavior_checks` covers only the listed scenario assertions. Review the
report's limitations even when the process exits zero. Native provider generation
pause and exact heard-position truncation remain unqualified. The checks reject
local interruptions and any decoded audio missing from the sink. Those counts
do not establish physical playback. Physical-room echo, speaker timbre, public
Realtime, working-model execution and durable steering need their own evidence.
The existing offline acoustic and owner/steering regressions continue to cover
those host paths where applicable.

## Replay through the complete application owner

The `owner` case runs the normal CLI, file-backed device callbacks, echo processing,
configured voice runtime, idle scheduler and correlated result delivery. Its working
HTTP service returns a deterministic battery-inspection result without executing
tools. The same evaluation driver replaces physical audio with paced file input
and rendered PCM output; the installed executable has no replay mode.

```sh
make build/voice-eval-driver tests/test_store
python3 tools/voice_eval.py owner --allow-live \
    --config "$HOME/.snajpagent/config.ini" \
    --fixtures build/voice-eval-fixtures \
    --output build/voice-owner-run-1
```

Use the same device-enabled build flags and dependencies as the candidate.
This case uses the synthetic delegation sentence from `prepare`, after one
second of silence. API keys must use environment or file references; literal
keys are rejected, including a separate resident transcription provider's key.
Configured provider names and authentication options remain intact. The generated
configuration retains references, never key contents.

A resident profile supplies `audio.conversation_model`, an absolute prepared
`audio.voice_assets` path and its recognition settings. Stored-login providers
also need the normal credential-state directory:

```sh
python3 tools/voice_eval.py owner --allow-live \
    --config resident-profile.ini --state-root "$HOME/.snajpagent" \
    --fixtures build/voice-eval-fixtures \
    --output build/voice-owner-resident-1
```

With `--state-root`, the normal CLI creates one new synthetic session in that
directory. The runner rejects pre-existing session IDs and reads only the new
session's journal. Existing conversations are never resumed or loaded. Without
this option, API-key evaluations use fresh isolated application state. Both paths
use an empty test home, disable skill roots and agent-document loading, and keep
the working HTTP endpoint local. No credentials are copied and no global
configuration changes. Ordinary stored-login refresh still applies.

The runner observes 35 seconds after the file-backed device opens, then sends
`/voice off` and `/exit`. Setup and cleanup have separate bounded waits; Ctrl-C
terminates and reaps its child. It performs no diagnostic retries. The normal
voice transport's retry policy remains active, and multiple observed voice starts
fail the case. Synthetic working retries are disabled. Resident mode uses several
API requests within one voice session; its report counts completed decisions and
recognition jobs. These are local observations, not remote billing receipts.
Existing evidence directories and output waveforms are never overwritten.

Success requires one delegation with the requested subject, one subsequent
working HTTP request and working turn, a matching completed result, and a later
assistant transcript containing the returned battery fact. Voice must remain
silent before the correlated result. Admission alone and an older assistant
answer cannot satisfy those checks.

Resident mode also requires one complete synthesized output, its matching delivery
boundary, and byte-exact PCM in the rendered stream. Missing endings, repeated
audio, internal gaps, unexpected pauses and discards fail that case. Slow local
synthesis therefore remains a failure even when every sample eventually arrives.

The private output directory retains `report.json`, the verified journal events,
working HTTP requests, uplink and rendered PCM. With `--state-root`, the original
synthetic journal stays in that root. Copies of the driver and canonical journal
reader pin the tested consumers even if another build replaces the original test
binaries. Rendered byte counts establish file output only; review its content
separately. This check does not establish physical audibility or reliable
recognition across other inputs. A provider recognition failure remains a failed case.

### First status question after idle

Use the resident `idle` case to ask for the pending task's status after 35 seconds
of digital silence:

```sh
python3 tools/voice_eval.py owner --allow-live --case idle \
    --config resident-profile.ini --state-root "$HOME/.snajpagent" \
    --fixtures build/voice-eval-fixtures \
    --output build/voice-owner-idle-1
```

The runner reuses the prepared recall sentence, “What are we doing in this
session?” It retains the whole silent prefix in the input and observes 70 seconds
after the file-backed device opens. The synthetic working service reports the
inspection as pending, including when voice asks it for status. A direct reply
and a source-correlated status query are both valid paths.

The fixed oracle requires one complete recall/status question and one reply
containing the pending-state fact. It rejects early recognition or speech,
recognition that starts after the retained prefix, rewritten spoken source,
duplicate replies, unasked working controls and uncorrelated status results.
The existing resident-media checks also require one complete, contiguous,
byte-exact output. Review transcript variations before treating an assertion
failure as a product defect; these are fixed-scenario checks, not a general
conversation judge.

The runner stops after observing eight completed voice decisions or four
recognition starts. A request may already be in flight when the observer stops.
These are evaluation bounds; product timing and retry settings remain unchanged.
This case covers digital idle. Recorded background and physical-room behavior
need separate evidence.

### Quiet interruption through the resident owner

Add `--case barge` to exercise a second request during an answer:

```sh
python3 tools/voice_eval.py owner --allow-live --case barge \
    --config resident-profile.ini --state-root "$HOME/.snajpagent" \
    --fixtures build/voice-eval-fixtures \
    --output build/voice-owner-barge-1
```

Use the existing synthetic fixtures from `prepare`. The first asks for a detailed
pendulum-clock explanation. After output starts, the evaluator inserts a quieter
copy of the Copper Otter inspection request into future file input. Division by
128 applies only to that fixture copy. The product's gain and detection settings
remain unchanged. A 60 ms delayed, half-scale copy of actual rendered output
provides synthetic feedback, including pauses and startup silence.

Review `injection.json` and `resident_media` in the report. Success requires
nonzero samples from the generated speech to overlap rendered speech, with
unheard speech remaining at the pause. The captured near signal must match the
prepared source after accounting for initial muted callbacks. Insertion-window
overlap alone does not pass. The model must explicitly resolve the paused output
by its ID. A resumed tail or an intentional discard must match the rendered PCM;
cleanup at the observation deadline cannot substitute for a model decision.

The quiet inspection must retain its source ID and full subject, dispatch once
and return a correlated battery result. The working HTTP request must preserve
both the original ASR text and the separately labelled paraphrase. A contextual
project name in either part can identify the subject; the evaluator never
rewrites the ASR. Exact recognition-text equality is reported separately in
`recognition_text_matches_fixture`. Review the retained transcripts for spelling
and interpretation differences. The first clock question may also be
delegated; the working fixture returns a matching explanation. Read-only
inspection tools do not count as extra working turns. Existing conversations,
working tasks and physical devices remain outside this test.

This case requires a resident conversation profile and observes up to 60 seconds
after device startup. It stops upon observing eight completed voice decisions or
four recognition jobs. These are local stop conditions; another request may
already be in flight. Inspect the retained failure instead of automatically
repeating a timed-out or unestablished-overlap run. Backend sample coordinates
and exact media do not establish physical presentation or word-level hearing.
