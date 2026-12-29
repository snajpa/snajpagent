<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Persistent voice interface

- **Capture:** [microphone ownership](#exclusive-microphone-access),
  [spoken input and task control](#spoken-input-and-task-control),
  [attachments](#shared-attachment-transition).
- **Audio path:** [resident speech](#resident-speech-integration) and its
  [library](../native/speech/README.md), [native streaming](#native-stream-redesign),
  [matching concurrent requests](#concurrent-request-correlation).
- **Reproduction:** [opt-in diagnostics](#opt-in-diagnostics) and the
  [voice evaluation procedure](../tools/voice-evaluation.md).

## Exclusive microphone access

Session owners sharing a state directory use a nonblocking lock on the private
`capture.lock` file. Voice takes it before connecting and holds it through
mute, renewal and device shutdown. Dictation takes the same lock through
capture and releases it before transcription. Playback alone needs no lock.
The file stays in place. Closing the descriptor releases the reservation,
including after a failed start or owner exit. During an explicit session
transfer, the source closes voice before acknowledging release; the new owner
checks the reservation again when its attachment is bound.

## Resident speech integration

`native/speech` provides a local synthesis library with per-utterance cancellation,
strict EOS completion and a borrowed-PCM C interface. Its pinned numerical engine
uses the repository's tensor-file I/O and selected-model tokenizer. Build and
file-only media checks are documented in `native/speech/README.md`.

The resident conversation owner remains experimental. Portable Linux x86-64 and
macOS 11 recipes link recognition and synthesis; custom builds use
`WITH_RESIDENT_VOICE=1`. An explicit audio
`conversation_model` and prepared `voice_assets` directory select the configured
Responses route. The existing session owner remains the only executor. The library
build alone changes neither `/voice` selection nor the installed configuration.

Resident recognition defaults to local Whisper. The explicit `provider_transcription`
setting uses the existing audio-provider transcription API and `transcribe_model`.
An explicit `transcription_provider` can route resident recognition to a different
configured provider. It defaults to the conversation's audio provider. Microphone
audio goes to the recognizer; recognized text and coding context go to the
conversation provider. Each request uses its selected provider's credentials and
the recognizer's credential is filtered from its returned text before publication.
Missing selected credentials stop startup before capture. The choice neither
changes native Realtime nor selects a fallback after an error.
The voice-start journal event retains the recognition provider and requested
transcription model. Its enclosing provider/model fields still identify the
conversation configuration, not the recognizer's effective account or model.
This changes the audio disclosure and billing boundary, so it has no automatic
fallback. The same worker owns an immutable full-source snapshot, cancellation and
join. The linked media encoder writes lossless FLAC from the mono 16 kHz PCM16
snapshot, preserving every sample without activity-based trimming. The worker
releases its temporary raw snapshot after encoding, before uploading the
FLAC. The owner retains the original uncommitted source for corrections. The
12 MiB limit bounds encoded output throughout writing. Encoding checks cancellation
between frames; partial output is never uploaded. Custom builds without linked media reject this
mode before opening capture. Superseded
results cannot advance input or authorize work; a later checkpoint includes the
uncommitted source again. Provider requests use the established credentials,
timeout and single-attempt audio transport. Empty text represents no recognized
words. Malformed responses, upload-limit violations and HTTP errors stop the owner.
Long or incompressible inputs can still exceed that encoded-byte limit. Retained
source memory remains a separate duration-qualification concern.
The owner filters recognized text from both local and provider recognition before
diagnostics, conversation history or work admission. Registered secrets are redacted;
the retained source audio stays unchanged. Provider asset pointers are excluded from
conversation history. Synthesis remains local.

The portable dependencies use a pinned Rust compiler and standard libraries,
offline locked Cargo sources and static Whisper. Accelerate supplies the Mac
numerical backend. Generic CPU builds avoid assuming build-host instruction sets.
Older x86 CPUs remain a throughput limit: the tested E5-2650 v2 generates speech
more slowly than playback. Numerical experiments are separate from these recipes.
Target-specific source notices accompany each output. Cross-compilation alone
does not qualify recognition, synthesis speed or final application linkage.

`tools/native_voice_assets.py` prepares a digest-checked public bundle with source
and license records. Speech weights, tokenizer and Alba state come from the same
English October 2026 checkpoint directory. Precomputed state belongs to its
training checkpoint, even when another cache has compatible dimensions.
The preparer rejects mismatched cached files and verifies an existing bundle
without overwriting it. Runtime asset loading remains local and explicit.

Continuing speech cancels recognition of the superseded source snapshot. The
worker acknowledges cancellation and joins before the next snapshot starts;
the uncommitted audio remains available to that next recognition job.
The pinned Whisper scheduler forwards the abort callback to its computation
backends. Acknowledgement waits for the current operator, rather than a whole
encoder pass. Device closure precedes worker joins during shutdown.
Each capture batch starts with the existing control handler. Mute, off and
lost-attachment handling remain reachable while capture stays queued. Gated
capture still uses the shared device-failure exit.
After processing each batch's activity, the owner services the synthesis handoff
and playback queue. A sustained capture backlog therefore cannot strand a
producer waiting to deliver its next speech chunk. Playback submits the available
chunk up to the device queue's capacity, preserving any unqueued suffix. Activity
can still pause that queue before more output is submitted. Recognition, model
decisions and work admission retain their existing source-freshness boundaries.
After queuing readiness, the resident owner marks the shared lifecycle as
announced. Direct shutdown then retains a final stop record when the normal
service loop has not yet published completion. The existing recorded flag
prevents duplicate stop records.

Recognition evaluates no-speech probability from the current window's
start-of-transcription token. The pinned decoder explicitly computes that logits
row and selects its position after any text prefix. Batched decoding otherwise
refreshes only the last prompt token and can leave earlier rows stale. The
correction preserves the model, silence thresholds and confidence combination;
long quiet inputs can still produce incorrect words.

The owner clears the detector's recurrent state before its first streaming call;
allocating the model alone leaves that state uninitialized. Speech activity uses
Silero's 512-sample windows with the preceding 64 input
samples. The pinned dependency retains both waveform context and recurrent
state across streaming calls and clears both on an explicit reset. Synthetic
reference tests cover batch input, streaming, reset reuse and a partial final
window. The resident owner also resets neural activity state at each acoustic
checkpoint, before waiting for recognition or a model decision. This reset keeps
earlier loud speech from hiding a later quiet input. Recognition retains the
complete uncommitted source; only semantic completion or an owner receipt consumes
it. Model weights and thresholds stay unchanged.

A successful local decode establishes an acoustic interval while its text remains
provisional. If more speech arrives before semantic consumption, local recognition
starts at that interval's end. It retains the earlier text verbatim and appends the
new decode within the same pending input identity. The logical source still starts
at the unconsumed boundary; diagnostics distinguish that source from each decoded
window. A cancelled decode establishes no interval. Empty recognition preserves
the previous prefix but leaves it stale for action admission. An owner receipt
that changes the logical source invalidates the combined draft and any running
decode based on it. Configured provider recognition continues to receive the full
unconsumed snapshot.

Duplex capture uses linear echo cancellation. Nonlinear residual suppression and
generic noise attenuation are absent because they can hide quiet input from
speech detection. The microphone gain and constant frame delay stay unchanged.
This capture behavior also applies to the native and public Realtime paths.
Hardware-free tests cover cold echo and quiet doubletalk; physical-room behavior
remains separate from these controls.
Active capture measures playback-reference activity on the same 20 ms frames
used by the echo processor. The selection applies to the delayed microphone
frame before advancing the reference tail. Later playback in a large callback
cannot activate echo processing for earlier complete frames. Muted capture retains the
rendered playback tail for unmute.

The owner keeps recognition's source revision separate from a model request's
revision. Later activity invalidates earlier unadmitted words even if a subsequent
recognition produces no text. Such a draft neither authorizes work nor becomes a
final user transcript because a background observation arrived. An owner receipt,
not a model proposal, consumes a submitted source interval.
Freshness includes the draft's starting sample as well as its activity revision.
A late receipt can supersede an already-recognized draft without another activity
change. Accepted requests retain their read/result chains.

Each pending resident input has one host-assigned identity across recognition
corrections and its final transcript. Queuing that final notice retires the matching
preview. A publication failure leaves the source unconsumed and stops the resident
owner with an error. The common notice queue retires previews only after retaining
their corresponding notice; queue acceptance still precedes durable journalling.

Consumed audio prefixes are reclaimed at conversation, admission or capture-mute
boundaries. Sample positions remain absolute. The next partial activity block and
all uncommitted source remain available; running recognition owns an independent
snapshot. Relocation occurs when the reclaimable prefix is at least as large as
the retained tail, so recovering a small prefix does not copy a large pending
utterance. The allocation is reused. Long idle and uncommitted intervals still
need duration qualification; activity detection alone never discards source.

Input, retained-playback review and working-result notifications have separate
pending state. Discarding an obsolete model response preserves an unseen result.
New activity or capture mute also cancels the obsolete request, including a
pending token count or compaction. The owner returns to input processing without
awaiting that response. Partially received decisions stay unadmitted; unseen
working results retain their pending state even when the new recognition is empty.
Cancellation describes the local request; provider-side execution has no receipt.
A resume decision preserves simultaneous working news; background-only assessment
waits for completed playback. A correlated terminal reply can continue the
interrupted conversation while output is paused, whether it comes from a read,
an accepted work request or a refused submission. Reply scheduling is separate
from the read-chain permission to act on fresh source. Admission receipts close
their API calls without scheduling a spoken acknowledgement. If the correlated
outcome arrives before a trailing receipt has entered any provider request,
the outcome closes that call instead. A published receipt stays in chronological
order. The queued work's regular response remains in the context preview, while
its correlated outcome schedules the reply. When the model
resumes an old answer, unreported work outcomes remain pending for a later safe
boundary; a read result used to choose that disposition needs no extra assessment.
Source freshness and unanswered-call checks still govern the continuation.
Empty recognition with an uncommitted draft permits a
clarification decision with work tools disabled. Microphone mute releases an
activity-induced playback pause after the device acknowledges capture mute.

Playback completion is independent of input activity. If the callback consumes
the last frame before new input pauses playback, the owner settles the completed
answer and releases that empty pause. Queued audio keeps its pause. Completion
uses the callback control boundary to observe the delivery cursor after the last
callback publishes it; the next reply can then use the device.

The resident request combines retained dialogue with one current working snapshot
and an 8 KiB rolling window of working-update text. New completed public working
responses schedule a voice assessment at the next safe input/playback boundary;
several updates during playback coalesce into that assessment. The model may
remain silent when there is nothing useful to relay. Token deltas and internal
tool/process receipts do not schedule these assessments. Completed public output replaces
token fragments; repeated full-state projections and the connection's own voice
transcripts are excluded from updates. Correlated tool receipts and later results
remain chronological conversation items. Full working records remain pageable.

The resident input budget is 32,000 tokens. Preflight uses the configured count
endpoint when available. Otherwise it estimates from encoded request bytes and
reported input usage; this estimate does not enforce an exact provider-token
ceiling. Journal records distinguish preflight estimates, exact counts and actual
response usage. Generation and hidden reasoning have no additional local token cap.

When a request exceeds the budget, configured native compaction reduces the
completed history through the same provider and model. The current provisional
transcript remains verbatim outside that prefix. The returned history replaces
the old prefix only after validation and a second budget check. An unavailable,
failed or still-oversized compaction stops voice with an error; full public dialogue
and working history remain in the journal. Compaction adds no action authority.

Normal source includes file-only CLI regressions for these contracts. Exact
accounting on routes without a count endpoint, long-duration source retention,
Linux synthesis performance and broader acoustic qualification remain unfinished.
The resident path is not a new default.

## Required behavior

Voice is a live input/output interface to the existing coding session. A user can
continue speaking while the agent works, ask what it is doing, correct its
direction, give it another task, and hear a concise account of the result.
The application is one coding agent with CLI and voice interfaces. In conversation,
the model means the working model; the voice model provides the spoken interface.
Its initial context explains that environment and includes the current slash-command
help from the same catalog used by the CLI.
Starting, completing, failing or interrupting coding work leaves voice enabled.
The requested mode stays enabled until the user turns it off. Muting affects
microphone forwarding independently of coding and playback.

Prolonged listening and conversation coexist with asynchronous discussion and
control in the same enabled session. Connection renewal and bounded live-context
maintenance preserve that continuity without replaying audio or accepted work.
There is no separate asynchronous interaction mode or fixed turn-taking script.

Current source tracks concurrent protocol and application handoffs, matching
results and nonfatal native capacity refusal. Native client delegation is its
handoff boundary; public Realtime waits for correlated final ASR. System
instructions define the conversational voice model and the task-performing
working model. State, output and correlated results come from the session owner.

Voice delegations reach the working model through the existing host admission
path, with no intermediary reasoning conversation. The voice model has only
working-model interaction capabilities: inspect state/output, submit or steer
work, and request exact-turn cancellation. It does not independently read files,
execute commands, or operate the UI. The existing working-model
`voice_output` tool queries readiness or queues optional speech separately from
correlated replies. Each has one pending slot. The connection owner delivers
correlated replies first; optional speech still waits for the safe conversation
boundary. A native input turn can therefore receive its required reply before
final ASR even when optional speech is queued. Connection renewal and close
retain the unsent-output notice without replaying either pending message.
Native speech uses speakable session context; public Realtime
uses a host-labelled message and its normal response scheduler. Queue and
protocol-preparation records make no playback claim. Advertised expiry and validated
temporary provider-service errors renew the physical connection while retaining
the logical voice conversation. DNS/connect/timeout failures before an HTTP response and
abrupt WebSocket EOF also renew. Classified capacity recovery rebuilds recent
history under a new connection identity. Remaining transport-cause classification,
proactive 32k renewal and older semantic continuity remain open.

Native call creation carries the owning session ID through the existing provider
connection metadata. The ID survives physical renewal and off/on in that session;
a new session has its own ID. The session owner copies it before starting the
connection thread. Per-connection diagnostics keep their separate identity, and
the sideband still attaches by its returned call ID. The gateway's existing
affinity policy controls routing; the client neither names an account nor
guarantees an effective model or voice identity.

Native `session.closed` is a terminal application event. The protocol stops
accepting input/results and retains the reason and final usage in a
`provider_session_closed` notice. The connection owner stops capture and
application writes immediately, without waiting for a WebSocket close or
classifying a later close code as a retry. The transport sends no redundant
`session.close` after confirmed finalization. Normal closure freezes the received
RTP suffix and drains it together with device-queued output. The finite playback
duration and device latency bound cleanup when callbacks stop progressing;
incomplete drains are diagnostic events. Content-policy closure and explicit
stop/detach discard pending output. Accepted working-model actions retain their
own lifecycle; terminal voice closure does not replay or cancel them.

For a locally initiated stop, the owner closes the audio device and stops RTP
admission before finalizing the native session. The transport completes one
`session.close` write under backpressure and waits within a three-second cleanup
budget for a validated `session.closed`. It reuses the owner's receive buffer so
a partially read frame keeps its prefix. Unrelated late events cannot produce
speech or admit work. A confirmed receipt retains reason and usage; timeout,
invalid receipt, unfinished outgoing message or earlier transport closure records
unconfirmed finalization. Cleanup always releases the transport and never retries
the application close. The unconfirmed notice stays local and out of voice context.


## Native stream redesign

Status: implementation and qualification are in progress. The starting source
map was verified at `3fe1189c`; the following sections describe the target source
contract. Deployment evidence remains in the qualification and delivery records.

The native connection will carry continuous microphone and reply streams. The
device owns echo cancellation, capture privacy and playback timing. The native
provider owns conversational turn-taking. Captions and work requests remain
observations and control messages alongside those streams. They do not decide
which microphone or reply samples survive.

The present native speech classifier has three effects: it admits microphone
samples, flushes queued playback and discards new decoded reply samples. A quiet
question can fail its playback-interruption threshold and disappear from input.
Speaker echo can pass the same threshold and destroy the answer. These effects
belong to different owners and must be separated.

### Responsibilities

| Module | Owns | Interface to the next owner |
| --- | --- | --- |
| Audio device | Capture and render clocks, actual rendered echo reference, echo processing, rings, mute acknowledgement | Timestamped microphone PCM and queued reply PCM |
| Native media transport | Opus packetization, RTP sample clock, packet reordering and decoding | Continuous media, independent of control-socket writes |
| Voice protocol | Provider events, source identity, captions, delegation correlation and provider-specific interruption controls | Typed notices and correlated results |
| Session owner | Journal, user-input admission, working-model execution and durable work outcomes | Existing bounded mailboxes to the connection owner |

The existing device callback, connection thread and session owner remain. This
change needs no new thread, helper model, device, provider connection or user
setting. The existing native and public transports are the two concrete protocol
implementations; their different media contracts remain explicit.

### Media contract

The native owner attaches the control socket before applying the remote media
answer. Incoming RTP enters the existing bounded queue immediately, including
before the first consumer poll. Device activation does not gate received media.
Queue overflow remains an explicit transport failure. Microphone activation
still waits for the terminal and initial-history boundary.

Every captured native sample passes through device processing to the native
packetizer while capture is enabled. Microphone amplitude, local speech
classification and reply playback cannot replace that stream with silence.
Capture permission, explicit mute, attachment loss and connection lifecycle
remain authoritative. Echo processing continues to use actual rendered samples.

Every decoded native reply sample enters playback once. A local speech estimate,
input transcript or assistant transcript completion cannot flush or suppress it.
The provider can alter its generated stream in response to speech. Explicit stop,
detach and transport failure retain their existing local discard semantics.
Playback backpressure remains an explicit failure rather than a successful
return that silently drops audio.

The initial comparison retains the existing 180 ms capture delay to isolate
ownership changes. The implementation removes that classifier look-back and its
24-to-8 kHz resampler when no consumer needs them. The device's 20 ms echo-processing
delay remains. Device sample positions continue through packetization; removing
a fixed delay does not introduce timestamp gaps or replay buffered input.

Native RTP has no client-visible per-response audio identity. Sideband transcript
IDs therefore cannot safely identify a prefix to discard from its media queue.
The redesign preserves queued audio instead of speculatively pausing and deleting
it. Native remote cancellation and heard-position truncation remain unverified
capabilities. Public Realtime retains its explicit response cancellation and item
truncation path. Its device owner snapshots delivered frames and clears queued
playback at one callback boundary, then reports that cursor for item truncation.
Device buffering prevents an exact acoustic heard-word claim. Both paths report
only the outcome their protocol establishes.

The device also exposes a queue-preserving local pause for the resident voice
replacement under development. Pause and its delivery cursor share the callback
lock. Paused callbacks render silence and continue capture with that rendered
reference, leaving queued PCM and the stream-end marker intact. Resume drains
those same samples. Discard clears the queue and pause together so a replacement
answer can play. This local control supplies no remote cancellation or word
alignment; the existing native and public protocol paths keep their respective
interruption behavior.

### Control and work contract

| Input | Effect |
| --- | --- |
| Capture mute | Stop microphone forwarding and clear retained microphone/encoder state; reply playback stays independent |
| Voice off or terminal detach | Stop capture, close the connection and discard queued playback |
| Native user transcript or delta | Retain source/caption state; preserve its identity and incompleteness. Idless segments remain captions; identified finals own the finalized source text. |
| Native assistant transcript completion | Finalize transcript presentation; keep remaining media playable |
| Native delegation with no request text | Send a correlated refusal and retain its identity; admit no work and keep voice available |
| Local buffering or expiry notice | Display it and retain the typed journal event; leave it out of the voice context feed |
| Correlated work result | Deliver to its existing call even if final input ASR is still pending |
| Background state or standalone output | Coalesce unchanged updates and wait for the existing input/output boundary |
| Connection replacement | Retire old transport IDs and media; retain accepted work and source-labelled history |

The protocol exposes readiness for a correlated result separately from readiness
for unsolicited context. The owner must not infer both from a generic
`user_speaking` flag. A native delegation can need its result before the provider
finishes ASR. Background updates still wait for open input and playback to settle.
Decoded media establishes playback activity even before the first assistant turn
has an identity; missing sideband metadata cannot make that interval idle.
The session owner remains the only authority for admitting or executing work.
Public Realtime keeps each nonterminal owner receipt labelled with the original
call ID and tool. The later terminal value remains that call's sole function
output, including when another spoken turn occurred between acceptance and result.

### Implementation and acceptance

The first change removes native PCM classification from the protocol module and
connects the existing device and media interfaces directly. It deletes native
listening/input-open state, the classifier delay and unused dependency plumbing.
It keeps protocol bookkeeping for background scheduling and separates result
readiness from media state. A larger transport framework or replacement echo
library would add scope without addressing these ownership faults.

| Source area | Affected responsibility |
| --- | --- |
| `src/app_voice.c`: `owner_capture`, `owner_play`, `owner_interrupt`, result dequeue | Direct media routing, explicit discard and result/context scheduling |
| `src/audio_device.c`, `src/pcm.c` | Existing echo processing, clock continuity, mute and playback queue contracts |
| `src/voice.c`, `src/voice.h` | Remove native acoustic decisions; retain provider-specific control and source correlation |
| `src/voice_rtc.c` | Preserve encoder reset, RTP timing, reorder and explicit flush behavior |
| Build/dependency recipes | Remove the unused classifier without removing Speex echo processing |
| Transport tests and voice evaluation tools | Assert media preservation and conversational outcomes through actual callers |

Permanent tests must fail the current quiet-overlap loss and local self-interruption
before the change. They must also cover fragmented callbacks, mute/unmute privacy,
missing input ASR, late transcript completion, result-before-final-ASR, pending
control writes, explicit stop, packet loss and connection replacement. Existing
public-protocol interruption and source/secret protections remain covered.
Tests of the removed gate are replaced by these observable contracts; echo
measurements remain diagnostics and are not relabelled as conversational proof.

Configured-provider qualification covers continuous rendered speaker feedback,
quiet speech during a reply, simultaneous near speech and echo, and keyboard/noise
without a user turn. It measures false user turns, unintended delegations, locally
discarded reply samples and complete request/result flow. Synthetic feedback does
not establish physical-room performance. Unknown native interruption behavior
remains a qualification gap until exercised on the configured route.

Delivery uses the existing development-build and rollback procedure. Increased
false turns, lost request source, muted-input leakage, reply loss or blocking of
correlated results rejects the candidate. No session-owner restart or provider
configuration change is part of migration. Installed processes adopt the new
behavior only when subsequently started from the new executable.

## Ownership and lifetime

Duplex capture uses SpeexDSP's adaptive linear echo filter inside the device
owner. The reference is the actual rendered PCM, including prefill silence. A
causal centered fit estimates the dominant delay and coefficient across the
filter tail. It observes raw input before an aliased output can overwrite it.
The fit includes the existing DC-notch response when proposing background
weights. It compares the fitted estimate with a zero-coefficient path, so absent
echo can replace a retained estimate that adds playback to the microphone signal.
Publication follows current-frame output; the unchanged foreground
rules validate the next frame before using those weights. The adaptive multipath
filter remains active. Saturation prevents publication, and reset clears pending
proposals and prefix statistics.

Reference spectra stay in a ring. The fit derives delayed prefix moments from
its raw history and uses caller-owned FFT work buffers, avoiding spectrum
relocation and completed-transform copies. All estimator storage is allocated
when opening the filter. Callback processing allocates no new estimator memory.
FFTW builds use estimated plans at initialization, keeping transform benchmarking
off the voice-start path. Plan and buffer allocation failures return an error.
Callback sizes adapt to 20 ms frames with a requested 250 ms filter tail for
device delay and room reflections. Outside rendered echo and its tail, capture
preserves the raw microphone samples; idle suppression can obscure quiet speech.
The filter continues running to retain its state for playback transitions.
Two alternating raw frames and two linear-output frames give both selections
the same 20 ms delay without another per-frame copy. Capture and render keep
their 24 kHz clock.
The device owner also owns the filter state; processing adds no device, worker
or provider connection. Standalone dictation and file playback retain their
existing sample paths. Assistant activity does not gate the microphone, so
near-end speech can interrupt a reply. While mute is acknowledged, unmute clears
partial and retained raw/linear capture and resets the echo filter before
admitting fresh samples. Native
input clearing also resets Opus encoder lookahead, so previously captured
samples cannot reappear in the next encoded frame. Autoconf dependency recipes
supply the filter across portable targets.
The callback counts all 24 kHz capture frames, including muted frames. Fresh
capture carries its first-sample position through partial reads to the existing
native packetizer, which maps it to the 48 kHz Opus RTP clock. Muted time remains
an explicit timestamp gap; packet send timing does not define sample time
(RFC 3550 section 5.1; RFC 7587 section 4.1). The mute acknowledgement protects
the capture-ring reset and its read position together. Counter arithmetic wraps
with the RTP clock, and a partial encoder frame accepts only contiguous samples.

The callback publishes its first-sample coordinate with monotonic time through a nonblocking
snapshot. The native owner maps that observation to the same RTP origin used for
packets. Sender reports project this source clock to report time instead of pairing
the last queued packet's timestamp with the current wall clock. This keeps sender
backlog out of the clock relationship required by RFC 3550 section 6.4.1. A busy
snapshot leaves microphone PCM queued for the next owner iteration. Callback
coordinates describe application delivery, not physical acquisition or presentation. The
packetization configuration stores the report reference as a modular steady-clock
offset. Grouped metadata fields retain the original object footprint; report
updates allocate no buffers and copy no PCM.

Hardware-free echo/double-talk tests cover sample flow; device qualification
remains separate (see `QUALIFICATION.md`).

Unmute requests a capture generation from the backend producer. That producer
clears cached conversion samples without resetting linear-resampling phase and
publishes the first fresh client-frame coordinate. The data callback excludes
earlier duplex-ring and fixed-callback samples, including an old prefix sharing
a callback with fresh input. Capture waits for the matching generation; playback
continues independently. Only the producer accesses converter state. These
coordinates describe buffered client frames, not physical ADC timestamps.

Keep the existing audio/connection owner and the existing coding/session owner.
The voice owner continues capture, playback, speech interruption and transcript
processing while coding is idle, queued, running or awaiting a tool. The session
owner admits its tool requests and remains the sole journal and execution owner.

Native capture goes directly from the device's processed stream to the media
packetizer. Echo-reference selection stays inside the device; the protocol owns
no capture classifier, resampler or onset buffer. The device's constant 20 ms
delay preserves sample count across raw/filtered transitions. Its sample clock
continues through mute, and explicit mute clears retained microphone and encoder
state. The protocol discards every known native input turn still awaiting
completion or work admission. Late events for discarded turns cannot authorize
work; admitted calls and reply playback remain independent. Physical noise and
echo qualification remains open.

The connection owner loads or refreshes credentials while the session owner keeps
servicing input and coding work. It publishes the completed credential and waits
for the session owner to retain its secret protection and refresh the initial
context before opening the connection. Cancellation or attachment loss interrupts
this wait; closing joins the worker before retaining final credential protection
and notices. Credential storage stays private to the current activation.

Native sideband turn completion describes the transcript, independently of device
activation or remaining media. It never finishes playback. Actual PCM requires an
open playback device; explicit stop and transport failure still discard output.

Track requested voice mode separately from connection/device readiness. Report
listening, muted, reconnecting and suspended states accurately. A recoverable
connection loss uses paced, interruptible recovery while voice remains requested;
discard unsent captured audio and never replay it automatically. Authentication,
protocol-integrity and device-permission failures require a visible explanation
and an actionable recovery path. Voice-off cancels pending reconnect work.

WebSocket close codes distinguish normal or temporary service completion from
terminal failures. Empty closes and codes 1000, 1001, 1011, 1012 and 1013 use the
existing replacement path unless a native session.closed event has already finalized
the application session. Policy, protocol and unknown codes remain terminal.
Close payloads are bounded by the 125-byte control-frame limit and validated before
classification. Diagnostics include the numeric code without remote reason text;
invalid data frames name their failing constraint. Unclassified libcurl receive
errors remain terminal because they also cover invalid WebSocket framing.

Provider error handling reuses the existing structured-error parser. Record its
validated code, category, bounded message and reported input/context counts through
the ordinary voice notice and session-owner journal path. Missing counts remain
unknown; invalid metadata must not become a capacity estimate. The outbound copy
uses the configured-secret filter. These observations supply recovery facts without
admitting actions. The protocol adapter distinguishes a validated temporary
service error from policy, capacity and malformed-error failures. Recovery consumes
that typed outcome, never the diagnostic wording. A fresh physical connection
keeps the logical voice conversation and its accepted work; its pending records retain their
original source, while old native call results and audio stay out of the new
connection. Replacement reuses the connection worker and provider retry pacing;
off cancels both backoff and credential waits. Existing handoff slots cover queued
notices and unfinished delegations across replacements. A full handoff mailbox acknowledges
new requests as unsubmitted. Once an old delegation settles, its obsolete native
call is retired; accepted coding work remains in the canonical queue. The new
connection observes late outcomes as source-labelled history. The transport also
distinguishes DNS/connect/timeout failures before an HTTP response, abrupt socket
EOF and the existing outbound-write stall deadline. These end the physical attempt
without replaying its partial writes. Native call setup validates its complete
HTTP error body with the common failure parser before deciding whether to renew.
Policy and capacity rejections take precedence over temporary service categories;
invalid or partial metadata cannot authorize renewal or publish partial facts.
Validated HTTP status, error metadata, reported counts and a bounded Retry-After
hint use the existing failure output and filtered owner notice path. Positive
Retry-After hints pace the next physical attempt; off remains interruptible.
WebSocket HTTP rejections, close frames, TLS failures and ambiguous send/receive
errors still stop voice. In particular, libcurl uses
receive errors for malformed WebSocket frames too; a generic receive failure is
insufficient evidence for automatic recovery. Classified capacity rejections use
the history reduction described below; remaining transport classifications stay
in implementation.

Terminal detach, loss, switching away and job suspension retain the existing
privacy boundary: stop microphone forwarding and playback immediately. A newly
attached terminal requires explicit reactivation; attachment alone never opens
its microphone. Accepted coding work and finalized transcripts survive.

Native media keeps its encoded reorder queue separate from device playout. A
missing packet gets one 60 ms reorder deadline. After it expires, conceal the
known loss burst without another wait per packet; receiving the next real packet
starts the deadline for any subsequent hole. Late packets remain retired, and
the same sequence arithmetic covers wraparound and interruption resets.

After device activation, native microphone frames continue through the media
transport while context or result messages wait on the sideband socket. Public
PCM shares its control socket and admits one audio message only after pending
writes drain. Both paths retain the existing stop, mute and device gates; the
initial history/snapshot activation barrier is unchanged.

## Shared context and tool boundary

Successful paged command reports reach the voice observer once, after the pager
finishes. Retaining a report for history does not deliver a live observation.
Directly rendered reports use the same observer. Voice-submitted reference
commands render directly, keeping pager input on the keyboard-driven path.
`/cat` remains an operator-only display
and contributes no file contents to voice history.

Maintain ordered voice conversation history. Native voice owns the current spoken
dialogue; live working-state snapshots exclude its latest ASR and generated reply.
Semantic state changes update the pending snapshot, while response-start/end ticks
and unchanged state produce no new snapshot. Public response messages retain their
progress/answer and completed/unfinished labels. Accepted operations retain their
identity through completion, interruption or refusal.

The working-model binding carries the durable goal status, policy-stop reason
and whether the retained turn belongs to a goal. An unfinished turn identity
does not establish that inference is running. Goal and policy transitions refresh
the existing snapshot; unchanged provider cycles remain silent. Goal status
describes automatic continuation, so a fresh user request can run while the goal
stays paused. Inspection retains the scheduler's holds and never resumes work.

The durable journal is the backlog. Forward observation uses the existing journal
cursor's sequence, byte offset and previous-record hash, verifying each envelope
and chain link without replaying the reducer or mutating live session state.
Each service step reads a bounded byte quantum; a consumer can pause before an
event or after consuming it. Advance the cursor only after consumption. New
commits remain available on later steps, so a slow voice connection needs neither
a lifetime scan nor an unbounded parallel queue of model output.
Public Realtime observation packets retain their session, journal sequence, event
type and fragment offset. Native delivery coalesces complete projected entries
into a pending 8 KiB working window. New entries merge with an unconsumed mailbox;
overflow evicts complete oldest entries, and a single oversized entry has an
explicit UTF-8 excerpt. Full records remain in the journal. Empty response cycles
do not create an observation. The voice owner combines pending state and working
updates into one logical background message. The window's entry identities remain
host-side, and repeated voice transcripts and tool-operation arguments are absent.

Native background context and unsolicited speech wait for identified native
inputs to settle, the active generated turn and its audio tail. Local quiet alone
does not release a provider input awaiting final ASR, including after delegation.
Discarded and failed inputs do not hold background updates. Decoded output
activity is tracked independently of caption completion. Once input and generation
settle, the owner snapshots queued/device latency and waits that duration plus
100 ms on its monotonic clock. Late activity
restarts the deadline; a shrinking queue cannot shorten it, and silent RTP need
not keep arriving. This changes scheduling, not PCM playback or input sensitivity.
Correlated delegation results bypass the background input/generation wait because
the provider can await them before ending its turn or finalizing ASR. Public
Realtime still defers results while its input-speech state is active.

The 8 KiB host window is a bounded working view, not a claim that old provider
appends are deleted. The required 32k total voice-context budget must preserve
instructions, conversation continuity and headroom as well as working context.
Exact native audio-context accounting and in-place reclamation remain unqualified;
the existing retained-history recovery is distinct from a rolling provider window.

Native session and delegation context appends drain as individual frames of at
most 500 UTF-8 bytes, matching the upstream client's conservative framing bound.
The connection owner retains one original queued message and one active fragment.
Each fragment preserves the append channel and delegation identity, and advances
only after its complete frame is sent. Existing send progress renews the stall
deadline. Off and connection replacement discard the pending remainder, while
accepted coding work remains in the canonical queue. Public Realtime messages
retain their existing framing.

Initial and refreshed textual context snapshots use the same configured-secret
filter as recorded voice events. Filtering operates on an outbound copy; the
working session's prompt, queue contents and authority records stay unchanged.
Native live observations select public response messages, requests and state text.
They omit per-token response envelopes and machine bookkeeping. The explicit
`developer` channel carries quoted historical data; an omitted channel can produce
speech. Completed, interrupted and failed response messages retain their labels.
Full structured records remain available through journal inspection. Historical
projection omits provider continuation and filters credentials before quoting JSON
or clipping an excerpt. The coding tool supplies configuration
and its current credential; voice supplies its retained credential protection.
This also covers old records whose text predates a configured secret. A protected
member name fails projection rather than becoming a renamed record. Source
records remain unchanged, and archived calls remain observation data.
Snapshot history uses an owner-local derived projection and the verified forward
cursor. Each call consumes at most the existing 4 MiB scan quantum plus one
complete record; later calls continue from the saved position. The projection
keeps the latest speaker excerpts and voice-queue outcome together, avoiding a
second status scan. Its storage stays bounded as the journal grows. Current
session fields carry `state_as_of_seq`; historical fields carry
`history_as_of_seq`, transcript sequences and `history_complete`. A partial view
does not claim freshness beyond its cursor. Voice service continues catch-up
between ordinary event-loop steps, including when no new utterance arrives.
The cache survives commits and pending-to-durable persistence, is freed on session
close and rebuilds incrementally after reopen. It is neither checkpoint state
nor a second authority. Live dialogue restoration on reopen is separate from
this latest-state projection.

Keep the voice model's stable instructions separate from historical data. Host
observations describe state; they do not become developer policy or fresh user
requests. Updating voice context leaves the working model's in-flight request,
cached prefix and progress intact. Discussing work does not implicitly steer it.

Startup scans the verified journal and keeps a recent 8 KiB serialized
history preview: 6 KiB for voice dialogue and 2 KiB for working history.
Each window evicts only its own oldest entries; the combined list retains journal
order and source labels. Working bursts cannot evict spoken turns. Oversized records have a marked UTF-8 excerpt; the original
records stay in the journal. `startup_history_complete` and
`startup_history_records` distinguish the preview from complete retained history.
Messages keep their roles and completed/unfinished working-output labels.
Repeated transcript excerpts and operation arguments stay in state inspection,
not in the initial preview.

Call creation sends the fixed voice contract in a developer `initial_items` entry
and the host snapshot in a separate developer entry. Historical records remain
quoted JSON data with their original roles; the snapshot itself is never labelled
as a user utterance. The native service has delegated a user-labelled startup
snapshot verbatim as work despite its historical-data footer. Assigning the host
role fixes that input attribution at call creation without filtering delegation
content, replaying old work, or waiting for final ASR. A live canary was ignored in
`session.instructions` but followed as a developer item. Large history documents
connected yet failed live recall, including when divided across several items.
The preview avoids both that failure and the observed 201/404 failure from large
separate-item lists. Neither the byte budget nor the canary proves the provider's
exact context limit. Credential filtering precedes preview clipping.
Live context and observation encoders append JSON after their host-data labels.
The canonical replacement encoder resets its destination and would erase those
labels. Protocol tests check the emitted label and decode the following JSON to
verify that quoted text, escaping and source values survive together. The same
append contract preserves the working-document list's path-only heading.
Capture waits for call acceptance, media readiness and device preparation;
cancellation remains serviceable throughout preparation.

The asynchronous duplex backend can run short of capture frames while servicing
an output request. Miniaudio's patched playback handler silences only the remaining
backend-format output after conversion. It preserves any converted prefix and
pending speech in the application and backend caches. It neither manufactures
microphone samples nor advances the application's delivery cursor for this
silence. Backend caches can contain samples already counted by the application
callback; that cursor is not a physical playback timestamp. The hardware-free
backend test enters below the application callback, including fixed-size framing,
instead of assuming simultaneous capture and playback callbacks.

Blocking duplex conversion advances the client-output pointer after each partial
conversion. A second backend write receives the remaining source frames instead
of replaying the beginning. Duplex capture ring initialization converts its
two-period padding to the client rate, matching the ring's capacity calculation.
Both changes backport miniaudio 0.11.26's low-level resampling corrections while
retaining the separate underrun and capture-loss patches.
The asynchronous playback cache holds a device period converted to client-rate
frames. Fixed-size callback buffering remains separate. These caches can contain
audio already handed off by the application when it pauses; the delivery cursor
continues to describe that handoff, not a physical heard position.

Asynchronous duplex capture conversion and ring failures end the current source
stream. The shared miniaudio patch returns the failing status and sends a
capture-error notification to the existing device callback. CoreAudio input-read
and capture-buffer allocation failures send the same notification while preserving
their existing callback return values. Application notification handling gates
forwarding and records a capture-loss fault using atomics. Both voice owners close through their existing
failure lifecycle and report the loss. Exact ring capacity is valid; rejected
input cannot be reconstructed or assigned physical timestamps from the remaining
callback sample counts. The fix adds no buffer capacity, retry or synthetic
microphone silence. The owner fixture injects the real backend failure to check
that truncated source does not reach recognition or work admission.
The CoreAudio regression uses a synthetic AudioUnit function table without
opening hardware. It exercises the real capture callback and buffer allocation,
including normal growth, both failure paths and later successful reads. A later
read cannot restore the broken source or release a queued pre-error prefix.
ALSA capture also reports loss when its read or wait path returns a fatal error.
Capture overruns end the stream before recovery can join samples across the
missing interval. Temporary unavailable and interrupted reads can retry; a stop
after either returns zero frames instead of converting the negative result into
an unsigned frame count. Playback keeps its existing underrun recovery.
The ALSA regression injects function-table results around real eventfd/poll calls
and invokes the application's notification handler. It checks that queued source
is unavailable after loss while healthy short reads and explicit stop remain valid.
The resident owner checks device faults while its microphone is muted, including
while a provider request is pending. A fault follows the same shutdown and error
reporting path as active capture. Healthy mute continues to gate input without
stopping retained playback or the voice owner.

CoreAudio capture checks consecutive valid sample timestamps against the preceding
callback's frame count. A missing or repeated interval reports capture loss before
forwarding the affected buffer. Device start and capture-device replacement reset
this comparison. A timestamp without the sample-time validity flag leaves the
comparison unavailable until a new valid timestamp arrives. These checks use the
driver's sample timeline, without inferring physical acquisition time from host
callback scheduling or application sample counts.

The startup fixture checks instruction/data separation, bounded previews and
complete journal retention through HTTP and backpressured TLS 1.3. Diagnostics
are tested enabled and disabled. The TLS cases require a Python runtime with
TLS 1.3 and OpenSSL and report a skip when unavailable.
Development installs also need the large-provider-upload check against the final
executable, because source-level dependency checks do not verify its linked curl.

The full journal stays available to the working model for inspection. Old records
never enter the live native context stream on reopen: that stream consumes model
time and can starve fresh input when used for archive replay. The live observer
retains its verified forward cursor and skips records before the connection's
startup boundary. New work output continues through the existing bounded mailbox.
A completed socket write establishes local delivery only; it does not establish
remote model adoption.

The native provider owns conversational turn-taking over continuous media.
Every decoded reply sample reaches playback without a local speech hold.
Correlated results can reach the provider before final input ASR; unsolicited
context uses the separate open-input and playback-boundary checks. Native RTP
carries no per-response audio identity that a caption can authorize discarding.
The native service rejects public Realtime `response.cancel`; accepted input
pause/resume controls do not establish output cancellation. Native generation
pause and truncation at the audible position remain unqualified. Explicit stop
and transport failure retain their local media-discard behavior.

Native partial and final transcripts carry audio-clock timestamps. The owner
tracks those timestamps within its existing bounded caption preview. A final
retires covered text independently of ASR spelling corrections and preserves
later utterances. Late mirrored partials cannot resurrect a completed preview.
The terminal shows the committed queue or steering receipt at conversation
verbosity without waiting for final ASR or the working result. The receipt is
local display output, not a request for the voice service to speak.
Work admission leaves identified input captions open while final ASR is pending.
These later updates feed the bounded preview; the admitted source snapshot stays
unchanged, and the final transcript retains its own completion boundary.
These live timestamps are consumed before durable transcript encoding. Caption
rows show a display-cell-bounded suffix so new words remain visible at the current
terminal width. The speaker label remains where it fits; narrow rows prioritize
the latest words. UTF-8 boundaries and the typed draft are preserved.

Native reply audio and assistant transcripts are independent of input ASR. The
service can answer quiet spoken questions without emitting an input transcript;
waiting for that event would discard the complete reply. Host feedback preserves
queued media instead of clearing it when the first result arrives. Startup sends
historical context without requesting speech, and the voice instructions require
silent restoration. Native input remains muted during preparation. Current native
speech already belongs to the provider conversation and is not recursively
forwarded as a new observation.

Capacity recovery renews the voice connection from the same bounded recent-history
preview used at startup. The session owner retains original dialogue and working
messages in journal order, labels unfinished replies, and redacts the outbound
copy against current credentials. Both native and public voice use this preview;
no independent summary request or maintenance-model worker remains.

After a classified capacity rejection, the socket owner closes and joins before
renewal. Capture stays off until the replacement is ready. A new connection
identity drops the old remote conversation and reconstructs recent text and current
state. Accepted work remains in the canonical queue; obsolete delegation IDs and
media never cross the connection boundary. The provider must have consumed fresh
dialogue or background updates before another capacity renewal is useful. A
rejection of the unchanged startup document stops voice with a diagnostic instead
of opening the same call indefinitely. `/voice off` cancels renewal.

The preview explicitly identifies omitted or shortened records; originals remain
available through the two history readers. Historical actions and audio are not
replayed. Recovery reclaims the old connection's accumulated context, but its
8 KiB serialized-history bound is not a token estimate for the complete request.
Proactive renewal within the required 32k window, preservation of older semantic
decisions and exact provider accounting remain open.

## Two-model control boundary

The voice model is the conversational interface. The working model performs all
requested work. State inspections and work admission are host operations, not
another reasoning-model conversation. General system instructions define that
split, preserve user corrections and distinguish acceptance from completion.
Snapshots explicitly identify the configured working model and whether it is
enabled. Work and action requests must be delegated even when addressed directly
to voice. Ordinary conversation and answers available in supplied context can stay
with voice. Delegation is silent; a promise to act does not count as a handoff. Only a host-supplied outcome establishes execution or
a returned result. A failed request never establishes that the working model or
its capabilities have disappeared. Silence keeps listening and accepted work running.

Public Realtime exposes `inspect_session`, `read_voice_history`,
`read_working_history`, `submit_input` and `interrupt_turn`. The history readers
scan the verified current journal and adopted history without starting or steering
work. Voice records preserve ASR/generated attribution; working records retain
request, steering and public output with completed/interrupted/failed event labels.
A page scans one existing journal quantum, returns up to 50 records (20 by default)
and stays within a 64 KiB record budget. Each record supplies up to 4 KiB of UTF-8
JSON text; `event_seq` and `offset` continue long records after redaction.
`next_before_seq` continues older pages, including empty incomplete scans.
These bounds limit one read, not the retained conversation. Provider-only payloads,
IRC private queries and unrelated events are excluded. The host rejects other tool names even if a provider emits one.
`inspect_session` returns the working task, response state and paged queue IDs.
`submit_input` targets an exact active turn for steering or `queue` for new work.
Stale targets are refused. Cancellation requires the exact active turn and user
intent. Existing keyboard controls remain the UI control surface.

Native Codex supplies client delegation instead of local function schemas. Live
probes did not reliably select named read-only operations, even with the effective
developer contract. Its supported recovery path delegates the user's context
question to the existing working model and waits for the actual result. There is
no helper model or natural-language tool classifier. For a structured delegation
that is actually supplied, the host routes an exact JSON `{ "tool": "read_voice_history", "arguments": {} }`
(or `read_working_history` / `inspect_session`) envelope to its read-only handler.
Other named JSON tools are refused. Ordinary source-correlated work delegation
goes to the active working-model turn, or queues and arms it when idle. It retains source ASR and the
voice model's interpretation separately. Handoff text contains those labelled
sources. The working model's standing instructions define voice-generated context
and approval boundaries; the host does not append another policy paragraph to
each spoken request. Native delegation may precede final ASR;
its provider-supplied input text is labelled as such when final ASR is pending.
Waiting for turn.done can deadlock a service awaiting the client result. A later
final transcript is retained without submitting the same work again. Public
Realtime still requires final correlated ASR. There is no independent file reader,
researcher or tool-selecting model behind the voice frontend. Correlated results
use the original call identity; accepted work remains durable when voice closes.
Native `delegation.ack_filler` is false. Queue and steering admission remain
in the session journal, without a session-wide context update while the native
delegation is pending. Public Realtime retains correlated admission receipts
without scheduling a response. Completed results use the original call identity;
native delivery uses `delegation.context.append` on the speakable channel. A live commentary-channel
receipt produced an acknowledgement, so commentary is not a silent completion path.

Steering correlation follows the canonical steering ID into the model request
that includes it. Normal completion can carry an unadmitted correction into the
next working turn; the voice call remains pending across that boundary. Terminal
results come from the incorporating turn's final answer or failure. Failure or
cancellation before incorporation reports that the steering never entered a
request. Results preceding the steering cannot become its outcome. The existing
eight-call bound and connection-retirement rules still apply.
The idle owner consumes newly requested steering through the same working-turn
path as typed input, including a retained turn whose goal is paused. This does
not resume automatic goal continuation. Without new input, resumed policy stops
and paused goals stay idle and publish an explanation. The idle-owner regression
uses a checkpointed retained turn, fixture voice admission, the actual interactive
loop and local provider HTTP; it checks the incorporating request and correlated
final result rather than manually completing the working turn.
The owner also checks durable first-context markers after resume, when the
in-memory wake flag is gone. Unadmitted steering can run; already admitted input
does not authorize replay of a paused goal's request.
Newly committed voice steering uses the existing submitted-input rollout path,
labelled "Voice steer saved". It retains source text and derived interpretation,
preserves the typed draft, and echoes neither duplicates nor refused requests.
The saved label establishes durable admission, not model delivery or execution.

Working-model text and results reach voice in journal order as passive context.
Routine prompt/spinner/token-estimate changes remain in the local history but do
not enter voice context. Instructions ask the voice model to relay meaningful new
information and report an unchanged waiting or failure state at most once, then
wait silently until new information or a direct question. They also preserve the
user's sentence boundaries and a consistent voice/persona. Routine thanks,
acknowledgements, promises to check and waiting announcements are explicitly
excluded; useful answers, new results and necessary clarifications remain. These instructions
constrain model behavior; fixture checks do not establish acoustic/model judgment.


Outbound tool replies and working results are filtered on the actual delivery
path before entering the voice owner's mailbox. Filtering a journal copy alone
leaves the independent outgoing payload unchanged. Session inspection protects
structured values before JSON encoding; queue previews protect full text before
clipping, so escaped credentials and cross-boundary prefixes are not exposed.
Already-bounded store snapshots use their shared excerpt marker and the existing
partial-secret span matcher at the excerpt edge. These projections retain original
journal records and canonical work state. Failures do not fall back to raw output.

## Spoken input and task control

Native incremental speech uses `input_transcript.added` and
`output_transcript.added`. These deltas carry text without an utterance association;
optional item IDs do not establish one. Coalesce previews per speaker, preserve
interleaving, and retire matching text when `turn.done` supplies the final
transcript. Text matching is a presentation heuristic; a mismatched final leaves
the preview intact. Final records retain the provider's utterance IDs.
Partial captions never submit work. Native `turn.created` transcripts and
`turn.delta` text with an explicit input identity also enter that input's bounded
source buffer. At delegation, any retained source accompanies the provider's
request as separately labelled, possibly incomplete ASR. A finalized transcript
takes precedence; later finalization never re-admits work. Duplicate turn creation,
muted input and unrelated turn IDs cannot donate text to the handoff. Source
overflow stops the protocol without silently clipping an action request.
Idless `input_transcript.added` segments remain presentation-only: their timestamp
alone does not establish an unambiguous utterance boundary. This preserves known
beginnings but does not guarantee complete source when the provider delegates only
a suffix and supplies the intervening ASR without a turn identity. Microphone mute
suppresses input previews while generated speech remains visible. Public Realtime
keeps its finalized-source admission rule.

Native per-speaker transcript segments own the live caption preview once that
feed is observed. Identified turn snapshots/deltas may mirror the same words;
they must not switch the preview back, erase its prefix or double its text.
Identified-only providers retain their existing preview path. Final transcripts,
muting and barge-in retain their normal completion/clearing behavior.

The voice conversation can discuss a task without submitting each utterance.
The native voice model delegates working-model requests to the client; public
Realtime uses its explicit working-model interaction tools. The host routes these
requests directly through the session owner. The working model retains its full
toolset and performs requested work under the existing permissions.
Relayed requests distinguish spoken input, derived interpretations and actual
working-model execution results.

Voice answers progress questions from current state. The working model offers
meaningful updates through `voice_output`; a correlated result wakes the voice
model when voice-originated work settles. Routine execution stays quiet. A voice
model can skip redundant updates and honor requests for quiet while work and
listening continue. Fixture coverage verifies routing and instructions; the
model's conversational judgment requires live evaluation.

When it requests an action, carry source utterance identities and transcripts
separately from the voice model's interpretation. Label native delegation input
explicitly while its final ASR is pending. Preserve their
order and relation to the current task. Fragmented speech must not silently
reduce an instruction to its final fragment. Clarify ambiguous intent or targets
before admission, particularly when speech could mean either a new task or a
correction to existing work.

Route a clear correction to the active turn through the ordinary steering path.
Route an independent task through the existing durable queue. Route explicit
work cancellation through the ordinary cancellation controls. Interrupting
spoken playback affects playback only. Voice start/stop/mute and status requests
are interface controls and need no coding turn.

The voice model proposes the route; the session owner validates and commits it.
Use the same permissions, approval requirements, control boundaries and journal
acknowledgements as typed input. A derived paraphrase cannot grant authority
absent from the source instruction.
An acknowledgement says whether an instruction was received, queued, admitted
as steering, refused or completed. Receipt alone cannot be reported as execution.

## Concurrent request correlation

Use bounded outstanding-request records keyed by connection and delegation/call
identity, with source utterances and the resulting queue, steering or control
identity. The existing session journal remains the durable authority; the live
map is only a connection-local projection. Results and acknowledgements must
return to the matching request even when they complete out of order.

Repeated delivery of an accepted request reuses its original identity. A duplicate
cannot execute again. Busy work, capacity exhaustion and a refused control are
ordinary per-request outcomes; they leave capture and conversation responsive.
At capacity, acknowledge that the new action was not accepted and preserve the
existing work. Malformed protocol input and broken correlation remain integrity
errors and must never be reassigned to an unrelated request.

## Agent feedback in speech

The model can use a generic voice-output capability to address the user
asynchronously. Its tool surface reports actual availability and delivery state;
existing user instructions determine when and how the model uses it. Do not bake
contact conditions, milestones, a dialogue style or attention-seeking scripts
into model-facing text. Future hands-free devices can use the same conversation
and control interface. An unavailable or privacy-suspended channel reports that
state without activating a microphone or silently choosing another channel.

Expose a bounded, redacted view of actual session state: active task, current
operation, queued work, accepted steering, meaningful milestones, blockers and
final results. Refresh it during execution, including process waits and provider
streaming. Status questions are answered from this view without waiting for a
coding turn to finish or adding a new coding request.

Keep progress context current without automatically speaking every tool event.
The models choose spoken output under the existing user instructions. Let the
user interrupt speech immediately and continue their sentence. Preserve the
ordinary transcript for details. Distinguish planned, running, failed and
completed operations explicitly.
Generated speech is not evidence that playback reached the user. Native media is
a continuous RTP stream with provider-controlled duplex timing. Transcript turns
can arrive before or after their audio and can contain recognition errors. They
do not flush, finish or gate playback, or delay new working-model feedback.
The startup guard waits for fresh user input or working-model output. Explicit
media cancellation retires the observed RTP sequence prefix, including queued
packets, so late duplicates cannot replay it. Public Realtime retains its
separate VAD interruption and item-correlated truncation path.

Distinguish user speech and voice-model replies with interface-owned labels in
conversation output and retained history. Preserve exact written text alongside
speech. Render voice-initiated actions and their outcomes through the ordinary
tool verbosity controls, including actions that affect the model. A spoken claim
does not replace the action result.

Voice activity now persists a prepared session before its first voice event.
Interface actions record their invocation before execution and their result
afterwards. Those records use ordinary tool-row and preview rendering with a
voice source label, independently of the working model's current response.

Session resume and `/history` include finalized voice transcripts and interface
action rows within the same bounded journal window as coding turns. The renderer
owns the ASR/generated labels in both live output and replay. Voice-only sessions
also replay; voice records leave coding-turn totals unchanged. Interleaved voice
records retain the current coding turn, with earlier committed response text
shown first. In-progress response fragments are consolidated when that response
finishes. Replay displays stored text and results without starting audio or
executing actions.

## Shared attachment transition

Shell attachment and typed session switching use the same attachment operation.
Voice-originated switching requests go through the working model; voice has no
separate UI command tool. Keep the
source usable until the destination acknowledges attachment; a failed switch
preserves the original target and conversation. Source-session work continues.
The terminal client queues input already readable in the same poll as destination
acceptance to the source before processing that acknowledgement. It drains the
queued source frame before changing peers: write-side shutdown lets the source
relay consume queued input and display acknowledgements before closing. Late source
controls cannot cross this drain boundary. Subsequent input follows the destination.

The private attachment protocol uses version4. Destination READY records acceptance;
the frontend sends BOUND after source drain, before new destination input. The relay
keeps an ACCEPTED phase under its existing handshake deadline until that frame
arrives. Semantic repaint output and output credits remain live, while UI attachment
identity stays zero and audio activation is refused. Premature, malformed or repeated
binding frames detach that peer. Incompatible protocol versions fail before
acceptance, leaving the source in place. Initial native-owner socketpairs already
belong to their frontend; reattachment and suspension continuation use the exchange.

An intentional successful switch preserves the requested voice mode independently
of whether keyboard or voice initiated it. Append an explicit session boundary
and destination context to the voice history. Pending actions, output and late
speech retain their origin, so switching cannot execute old work in the new target.
Actual detach, terminal loss and suspension stop capture and playback; ordinary
reattachment requires explicit activation. The shared dispatcher schedules source
preparation and returns to its caller, so the working model handling a voice-originated switch can
finish before preparation waits for handoff quiescence.

Source preparation has an internal pause/resume operation in the existing voice
owner. Preparation waits for pending handoff admission while accepted coding
work continues at the source. It joins the media owner, retains
final source notices and acknowledges the paused state through the journal and
visible UI. The public voice history and requested mute state remain in place.
Rollback checks the destination ID and original live attachment, then uses normal
connection renewal and history activation. Mute changes made while paused apply
to that renewal; explicit off uses the normal durable stop and prevents revival.
An existing provider retry keeps its delay and pending capacity work.
Journal or display failure stops voice through existing failure handling.
The attachment service advances preparation between ordinary owner work and
resumes the same lease on preacceptance refusal.

The store can open an exact source session's committed history prefix with a
read-only descriptor. The source supplies its end offset, next sequence and hash;
opening verifies the boundary record, then existing paged cursors verify the
visited chain. The view takes no writer lock, runs no reducer or repair and does
not adopt later appends. Closing it preserves the live source owner's lock.
Attachment uses this view to verify and copy the protected public archive into
the destination journal. Prepared records remain inert until adoption.

The paused voice owner captures this committed boundary after its media join and
UI acknowledgement. Its source export pages the verified prefix through the common
public projection and retained source protections. Pages carry source/destination
IDs, original sequence/type/data and completion status. The cursor binds progress
to this preparation; source appends stay outside it. Successful rollback, explicit
off or a later preparation invalidates the old export. Original ASR and acknowledged
UI records come from the journal even when the voice observer has not seen them.
The reader uses the existing byte quantum plus complete atomic records, without
clipping historical text. Provider checkpoint state and private continuations are
omitted. Corruption or protection failure discards the page without advancing its
cursor; protection that would change source/destination or event identities also
fails closed. A sealed archive reference travels in the attachment exchange; a
completed source scan alone neither adopts destination state nor starts audio.

OFFER contains two binary UUIDs, two offset/next-sequence/SHA256 cursors, source
sequence, record count and requested mode, using explicit little-endian integers.
The target identity is the destination of the existing SWITCH request. Preparation
progress renews the existing handshake deadline. Before READY, the destination
validates its local provider configuration and credentials without provider I/O,
copies and verifies the archive, and rechecks configuration. RELEASE requests
final source media retirement; RELEASED binds the final mode to the transfer
identity. The frontend waits for that receipt and remaining source output/EOF
before BOUND. EOF without the receipt cannot complete a voice switch.

The UI retains an observed BOUND receipt until the session owner consumes it, even
if the frontend subsequently disconnects. Adoption remains durable in that case;
starting audio still requires the exact live generation that accepted the transfer.
Initial mute is set before creating the destination media worker. A later ordinary
attachment cannot inherit that activation permission.

### Handover implementation decisions

The destination uses its own audio/provider configuration and resolves its own
credentials. Only the requested on/muted/off state and public conversation follow
the terminal. Source credentials, configuration objects, voice conversation state
and authority are never installed in the destination. Validate destination
configuration before READY; a preparation failure resumes the source through its
existing rollback path. A later provider or device failure follows ordinary voice
failure handling in the accepted destination.

Use the existing journals for preparation and adoption. The source seals a public
archive under a fresh transfer ID after completing the protected prefix scan. The
attachment exchange carries a reference to that committed archive, not bulk history
or a new pathname. The destination reads that exact source prefix, checks the
transfer ID and intended destination, and copies the public observations into its
own journal. Its adoption record follows complete verification and durable writes.
Prepared records alone do not enter active voice context. This leaves accepted
history independent of subsequent source deletion or credential changes. Ordinary
session work, queue IDs and provider execution remain at their original owners.

Archive observations retain their original session, sequence and event kind as
separate fields. Their public data stays structured in the current JSONL format.
The binary migration must give the archive wrapper explicit typed fields and encode
each enclosed public event with its concrete kind/version schema; serializing the
host record into an opaque JSON string is not the binary representation. Checkpoint
and provider-private omissions remain explicit. An event that cannot fit the
existing journal bound fails preparation without clipping it or changing owners.

The latest adopted archive becomes the conversation's history root. Loading or
exporting it does not prepend the destination's earlier voice conversation again.
Re-export preserves original observation identities, flattens already imported
observations, and excludes preparation records. This prevents an A-to-B-to-A switch
from recursively wrapping or duplicating the same conversation. Destination state
is appended as a new, explicit boundary after the carried source observations.

READY can accept the destination only after its history is ready for adoption.
BOUND remains the microphone activation boundary. The frontend's source drain must
also report the final requested voice state: a mode captured at initial pause can
be stale by then. Explicit off discards an unsent switch request immediately;
once offered, off travels as the final mode. Unapplied or late source
actions remain source actions and cannot be replayed against the new destination.
Loss of the frontend never serves as proof of a successful intentional handover.

The shared transition follows these decisions. Qualification must exercise the
real command queue and attachment exchange, including a voice
request for the switch itself, rollback, off/mute during preparation, repeated
switches, large original observations and replay after reopening the destination.

## Implementation and regression sequence

1. Reproduce a second native delegation while a coding request is pending.
   Keep the live conversation intact while reporting a correlated per-request
   outcome. Cover duplicates and transcripts arriving after delegation.
2. Replace singleton protocol/application bookkeeping with bounded correlation;
   connect queue admission, steering and controls to their existing durable paths.
3. Supply execution-progress context and concise spoken feedback independently
   of coding-response completion, with playback interruption and output limits.
4. Keep requested voice mode across coding failures and recoverable transport
   events, retaining explicit mute/off and attachment privacy transitions.

Extend existing protocol, session and interactive regressions. Exercise continued
conversation during a slow coding request and tool wait; corrections and a new
queued task; cancellation; out-of-order results; duplicate delegation; delayed
ASR; capacity refusal; playback interruption; failed coding; mute/off; and terminal
detach/reattach. Verify no lost source instructions, duplicate work, incorrect
result attribution, microphone restart on attachment or claims of unheard speech.
Use the existing synthetic device fixtures, then qualify the corrected Mac build.

### Opt-in diagnostics

The full-application `owner` evaluation runs the normal CLI scheduler and
correlated working HTTP result path with synthetic speech. It supports native
and configured resident conversation/recognition routes. Stored-login checks use
an explicit credential-state root and create one fresh synthetic session there;
they never load an existing conversation or copy credentials. Its test-only audio
device retains the production callback, DSP and rings while using paced files.
The working endpoint returns fixture text and executes no tools. The private
report distinguishes admission, actual working turns, result correlation and
rendered media. Resident checks require the complete generated PCM exactly once,
without an unexpected pause or discard; they make no physical-audibility claim.
The resident `barge` case adds a quiet synthetic request during rendered speech
and verifies its source, correlated work result and explicit retained-output
disposition. Its sample-coordinate checks do not infer physical heard positions.

The [native voice evaluation suite](../tools/voice-evaluation.md) drives the real
protocol and RTC media with synthetic PCM. It checks background silence,
updated-context recall, silent handoffs and requests spoken during a reply,
retaining decoded-versus-played counters. Provider generation pause remains a separate,
unqualified capability. The suite opens no audio devices or real session journals.

`--debug` enables detailed voice journal events for the current owner process.
It applies on a fresh launch or resume and is not persisted in resume options.
An attachment leaves the running owner's choice unchanged. The voice owner samples
media counters once per second and records selected provider, playback and context
boundaries. Samples carry connection identity and monotonic timing. They contain
counters, energy totals and selected event identifiers, never raw audio or transcript
text. A busy notice mailbox drops diagnostics before affecting conversation delivery;
the next admitted diagnostic includes the cumulative drop count.
