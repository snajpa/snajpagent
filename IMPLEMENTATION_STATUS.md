<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Implementation status

This page describes the checkout. Use `snajpagent -V` to identify a running
build. [Release notes](RELEASE-NOTES.md) describe the tagged version;
[Unreleased](CHANGELOG.md#unreleased) lists changes since then. See the
[qualification ledger](QUALIFICATION.md) for what each test established.

| Area | Implementation and limits | Contract |
| --- | --- | --- |
| Terminal and browser | [Sessions, reports and workspaces](#sessions-reports-and-workspaces) | [Interactive I/O](design/interactive-io.md) |
| Automation | [Goals, processes and roles](#goals-processes-and-roles) | [Goals](design/goals.md) |
| Provider requests | [Accounts, models and context](#accounts-models-and-context) | [Context lifecycle](design/context-lifecycle.md) |
| Execution | [Tools and rules](#tools-and-rules) | [Capabilities](design/tool-capabilities.md) |
| Connectivity | [Machines, IRC and transfers](#machines-irc-and-transfers) | [Remote terminal](design/remote-terminal.md) |
| Client builds | [Mobile](#mobile) and [media](#media-and-cross-builds) | [Dependencies](DEPENDENCIES.md) |
| Audio | [Voice](#voice) | [Voice interface](design/voice-interface.md) |
| Persistence | [Storage and recovery](#storage-and-recovery) | [Binary storage](design/session-storage.md) |

## Sessions, reports and workspaces

Use `-h` for shell invocation, `/help` for the current session and `:help`
for the workspace. The [controls guide](DOCUMENTATION.md#where-do-i-type)
shows how to move between them.

Native session detach prints a copyable resume command. Saved workspaces print
their return command after terminal restoration, using the current full ID and
nondefault dotdir. Workspace agent detach shows :attach SESSION_ID after release.

Session lists group attached, detached, running (attachment status unavailable)
and stored sessions under the STATUS heading, newest saved activity first
within each group. `-l` includes all running
sessions and up to 10 stored sessions; `-l N` sets the stored count, with zero
showing only running sessions. Resume pickers and `/session list` retain all
stored sessions. Listing remains read-only and preserves terminal width fitting.

Informational slash-command reports share the configured pager. Each invocation
collects its report before handing over the terminal; `/state` combines status
and goals, and `/history` reuses the existing event selection and renderer with
a thread-local report destination. Automatic resume history keeps its normal
display. Report capture excludes ordinary engine notifications and model output.
Verbosity queries use the engine report path; setting verbosity stays a local UI
control. Disabled/unavailable paging and startup failures retain direct output.
Pagers run asynchronously while provider turns, managed processes and IRC keep
progressing. Rendering retains incoming output until terminal ownership returns;
durable IRC records use exact journal event ranges across automatic checkpoints.
Model downloads stay queued during pager ownership.

The optional Vim workspace provides named persistent workspaces,
session/conversation buffers, split panes, retained-history navigation/search,
retrospective verbosity, visual selection, mouse controls and clipboard copy.
POSIX workspaces control existing native owners; Windows runs one workspace-owned
engine and keeps it alive when its panes close. Explicit quit ends that engine.
On POSIX, the same terminal emulator powers the full-page loopback web
terminal for both individual sessions and Vim workspaces. Releasing a mouse
selection copies text in the browser and in the native Vim workspace.
Classic Tab/Shift-Tab cycles opened channels, direct queries and connection views
with independent drafts. Vim Tab changes pane focus; :bn/:bp changes buffers.
Runtime activation remains explicit and WITH_VM=0 omits the module. See the
[design](design/vim-mode.md) and [qualification scope](QUALIFICATION.md).

### Input and presentation

Completed bracketed pastes request their final composer redraw, including when
the closing marker is the last byte in a coalesced native input batch.

Custom `[ui] prompt` templates expose `{operator}`, `{model_nick}` and
`{session_name}`. Nick fields follow accepted endpoint identities; saved names
survive resume and update on rename. Default prompts retain their existing layout.

- Private durable sessions, replay, steering, queues, goals and read-only turns.
- Terminal presentation of provider citation blocks as one compact reference
  (`[cite: turn 0-2]`); unknown or malformed blocks and all redirected, durable
  and provider bytes remain exact.
- Session-local prompt-entry history, restored on resume and seeded once from a
  global archive. Orderly exit merges only newly entered lines; active sessions
  keep stable Up/Down and Ctrl-R history.
- Live verbosity/view snapshots in model context, with progress guidance based
  on effective tool visibility, including chat suppression and one-shot streams.
- One rendering contract across verbosity levels: a logical tool block or
  streamed-output burst parks and repaints the composer once, start and outcome
  rows share the same short call reference, and one dim `[…]` marks cut or
  hidden display content while complete output stays in the durable journal.

- Width-constrained Markdown table grids with styled cell wrapping and framed
  narrow fallbacks; streamed/replayed source text stays exact.
- UTF-8 editing, resize/suspend recovery, Markdown, local verbosity and explicit
  IRC destinations. Config edits reload without restarting the session.
- Shared active/idle command admission, durable deferred controls, responsive
  catalog/compaction waits, command handling in queue edit/delete confirmation,
  and retained submitted-command transcript lines.
- History totals before/after replay; default one retained turn, including
  unfinished work. Queued prompts render once at dispatch with effective settings
  and a fresh display clock while original input provenance remains fixed.

## Goals, processes and roles

A session retains multiple independent persistent goals and model timers.
`/goal` lists every state; pause/resume without an ID apply to all unfinished
goals, and model lifecycle calls target individual IDs. Continuation runs while
any goal is active. New wording defaults to 4096 UTF-8 bytes while saved wording
remains readable. Native replay/checkpoints retain goal lineage, multi-goal skill
scope, timer IDs and recurring intervals. Timer input admission consumes or rearms
one schedule atomically, and recurring deadlines coalesce missed periods.

The program supports session-owned pinned PTY commands with model start,
list, inspection, input and stop controls. `/r` gives a compact ordinary-call-first
report; explicit stop disables saved resume hooks before signaling children.
Definitions survive compaction and replay. Enabled hooks run once for a newly
resumed owner; live attachment keeps the existing child.

`snajpagent top` supports field sorting and management, reverse order, help,
verified-owner kill selection, delay and width editing, highlighting, color and
resume-command detail. `W` saves defaults to the selected config; explicit CLI
options override saved values.

The program supports temporary project roles through `work_context`
enter/leave/status and project-aware navigation through `cd`. The same session
retains its model, broader assignment and persistent documents. Portable skills
are discoverable from project and configured roots; activation pins attributed
instructions with visit, task or goal lifetime. Resources remain lazy and skill
curation controls have been removed. See [project roles and skills](design/skills.md)
for the lifecycle and existing-workflow adaptation contract.

An unavailable saved working directory moves to home before model work resumes.
POSIX availability checks are bounded to one second. Recovery refreshes home and
explicit instruction roots and the skill catalog, retaining goals and commands.
The saved notice names the original and replacement paths until explicit
navigation; if home is also unavailable, recovery reports the failure.

## Accounts, models and context

Enterprise Codex personal access tokens use native `--with-access-token` login,
validated workspace metadata and the Codex backend. Managed tokens are reloaded
for each request and use the same Codex formatting/compaction/count behavior as
device login. Token rotation requires a new login; OAuth refresh is exclusive
to the existing device flows. Local HTTP tests exercise the real CLI/transport.

Provider HTTP requests explicitly use HTTP/1.1. The HTTPS ALPN regression
reproduces an HTTP/2 stream reset with the previous executable, then verifies
completion, no replay after partial output and rejection of an untrusted TLS
certificate. Existing transport retries and Responses validation remain intact.

Model-driven `select_model` choices now require an entry in the current model
cache, including its provider and effort. The tool's `cache` selector refreshes
provider catalogs and returns selectable rows; failed refresh leaves the prior
cache and model selection intact. Operator `/model` retains typed uncached
selection.

Context-capacity recovery survives new-input handoff and replay, reducing further
complete prefixes after repeated rejection. Prefix measurement is incremental;
request/summary preparation checks cancellation and the local prompt shows pending
interruptions. Automatic compaction announces progress. Response decoding accepts
completed announcements and empty text placeholders alongside usable output,
retaining final/refusal validation and corrections for genuinely empty replies.

Model-limit rules support provider-neutral `reasoning_efforts` arrays for catalog
rows and selection, plus an `image_tokens` per-image ceiling that local media
bounding uses on any route when exact counting is unavailable. Configuration
overrides discovery without altering its cache; explicit efforts remain available.
Numeric capacity provenance stays independent.

- Named providers and local model settings, shared secret sources, Responses
  streaming, model discovery, token accounting and native/fallback compaction.
- Reasoning content-part streams, including direct DeepSeek V4 Pro thinking and
  V4.1 Flash tool cycles/resume. The first completed message snapshot finalizes
  its streaming phase; later completed-phase conflicts remain errors.
  Completed plaintext/encrypted reasoning is durable provider-bound continuation,
  replayed with original tool-call pairing across cycles and resume, and included
  in compatible compaction input. It is excluded from public/history rendering.
  Compaction start/completion share that binding; overflow recovery after a
  binding change can rebuild an earlier complete prefix while retaining later
  history and preserving the previous output on interruption.
  Prompt-cache projection keeps timing, steering, recovery/correction and
  closure facts in conversation order. Each sent goal/display/process and
  work-note/banner snapshot is durably retained before its response; unchanged
  snapshots are deduplicated and the latest snapshot supersedes older facts.
  Fixed execution policy is invariant
  across ordinary continuations and IRC topology changes, including through
  instruction-hoisting gateways. Completed history retains its projection
  across turn boundaries until compaction.

## Tools and rules

The portable and native Nix builds use [BusyBox sh](design/toolbox.md) for
agent commands by default. `snajpagent busybox --list` reports the commands
that take precedence over PATH, including `rg` where supported. Explicit
paths still select host tools. See [target coverage](QUALIFICATION.md#bundled-command-tools).

Current source includes the shared native tool contract: required operands and
optional controls, explicit legacy spellings with ambiguity rejection, truthful
byte-limit naming, and compact verbosity-1 rejection rows in live/history views.
Fixed policy is system-level, with an explicit host continuation boundary for
all providers. Goal-turn requests retain labelled conversation-level transport
input through instruction-hoisting gateways, including with retained history;
original goal events and explicit pauses stay intact. In-progress interactive and one-shot resume retain original tool
calls and mark unknown outcomes without rerunning them; empty stdin needs no new
prompt. User, tool and saved reasoning data retain their provenance. These
behaviors are included in 0.99.8c; older release assets remain unchanged.

- Native exploration tools (list_files, read_file, grep) are declared and
  runnable in every turn; /ro remains inspection-only. New modification
  counterparts write_file (atomic whole-file create/replace) and edit_file
  (targeted exact replacement, unchanged file on mismatch) are workspace-relative
  and never follow symlinks. Verified by `tests/test_write.c`, the real-binary
  `tests/tools_e2e.py` suite (`make toolscheck`) and updated context/dispatch
  unit tests.
- Ordered `[rule NAME]` model tool-call filtering with JSON-pointer regex
  matching and allow/deny verdicts. Rejected calls answer a factual `rule_rejected`
  not-run result, journaled and replayed on resume; the engine is stateless and
  bounded, and configuration load rejects invalid definitions. Verified by
  `tests/test_rules.c` and the real-binary `tests/rules_e2e.py` suite
  (`make rulescheck`). Only the `out`/tool-call boundary is wired.
  See [rule semantics](design/io-rules.md).

- Parameter descriptions and current runtime settings in provider requests;
  actionable argument diagnostics and explicit requested/applied output limits,
  with latest-batch host feedback preserved across tiny output budgets.
- Independent tool-call batches, multiple managed command handles, bounded
  redacted output journals, native read/search and strict patch installation.

## Machines, IRC and transfers

Current source supports HTTPS on the browser loopback listener and verified
`ircs://` connections to the built-in server or another IRC server. Both use
Mbed TLS. Stable 0.99.11 uses HTTP and plain IRC for these features. IRC
listeners accept clients without a login.

The program reads INI drop-ins and named endpoints. Session endpoint aliases,
SSH connections, listeners and WireGuard roles survive owner restart through
journal replay. The owner checks current `[remote]` permissions before
connecting. Stable 0.99.11 reads the legacy `remotes.json` inventory.

The Linux, macOS and BSD releases link SSH, SFTP and VNC. Each session can
open a shared SSH connection for named services before contacting its
provider or MCP servers. The Linux and macOS builds also link a WireGuard
implementation for IPv4 client and server profiles. The system must permit
interface and route changes. See *Configured machines* in snajpagent(1).

Current Linux and macOS builds include named IPMI 2.0 and 1.5 management
and Linux local device access. CLI and managed tool commands use the same
operation list and controller policy. Serial-over-LAN takes the operator's
terminal. See *IPMI controllers* in snajpagent(1).

### IRC membership and replay

Hosted rooms accept 1,024 remote client sockets plus two local identities. Paired
agent/operator clients consume two slots. Rejection sends a bounded IRC ERROR;
clients surface the reason once per outage and distinguish handshake and retry
status. Live membership/completion remains dynamic; replay membership accommodates
1,026 members per endpoint and bounded human snapshots describe omissions.

IRC snapshots and steering are projected after complete tool exchanges, including
on replay of affected sessions. Interactive resume applies current startup
network roles and identity overrides before work starts. Existing journals retain
their original events and completed tool outcomes.

- Shared-IRC worker coordination: one discovered server per host, workers
  joining it as clients, and background room traffic that waits for the active
  turn, so a peer joining, being opped or leaving never ends another session.
  `~/ai/tests/test_snajpagent_shared_irc.sh` covers host survival and discovery,
  fresh and resumed workers, `--no-listen`/`--no-client` independence and a
  worker hosting its own server alongside the shared one.

### Terminal transfers

Remote tmux supports bidirectional native file transfers using its single writable
client focused on the agent pane. Checked envelopes preserve pane history while
other panes render; byte streams negotiate larger frames and stock Mosh retains
short title frames. The attachment profile includes TMUX/TMUX_PANE. Native file
drops over SSH and model send_file share this path; detached/control-mode or
ambiguous clients leave delivery unavailable. Existing owners require normal
exit/resume to load the updated native attachment draft and in-session code.

`snajpagent remote mosh HOST COMMAND...` separates Mosh options from the remote
command automatically, including commands with --resume or --attach. Leading
Mosh option values and explicit separators remain supported; abbreviated or
unrecognized Mosh options keep their native parsing and use an explicit `--`.

### Transfer history and coverage

Version 0.99.8c includes client-only `snajpagent remote COMMAND…`
and native POSIX workstation file endpoints via `/receive` (into the agent)
and `/send PATH` (to the workstation). The wrapper prefers the verified fast
SSH byte stream; stock Mosh uses a nonce-negotiated title-state channel with
short checked frames and keyboard acknowledgements. Workstation configuration
reads only `[terminal] download_dir`, defaulting to `~/Downloads`. Verified
uploads become private unsent attachments; acknowledged downloads display actual
local-path receipts. The trzsz-go client remains usable with explicit transfer
commands. Model `send_file` journals export intent before delivery and tries
screen-state mode when an attached interactive client lacks the fast reply.

Current source runs send/receive wire I/O in one owned worker and yields the
foreground after the configured tool wait. The model receives pending intent
while delivery continues. Completion retains uploaded files or removes the
acknowledged export on the engine thread before terminal input resumes.

The saved remote-session queue supports stable-ID listing, removal and clearing,
including stale sources; read-only permits listing only. Detached GNU screen
exports remain pending without protocol frames. Fast-client reattachment
redelivers at idle boundaries; Mosh reattachment requires an explicit send for
older queued items. Changed sources and uncertain outcomes remain pending.
Native selector input accepts a regular-file path. Stock Mosh 1.4.0 transfers
passed over local loopback and from a Mac to a Linux VM, including `--no-init`
and default prediction, with exact bytes, receipts and prompt reuse. The
screen-state PTY relay covers loss, replay, cancellation and resize. Desktop
GUI drag and bulk-throughput qualification remain separate. See QUALIFICATION.md
for terminal/SSH scenarios and file sizes. Native remote mode, downloads and the
durable outbox are included in the 0.99.8c stable downloads.

## Mobile

In current source, wide Android and iPad layouts support a session sidebar and
reversible expansion of one pane. See [Android tablets](android/README.md#work-on-a-tablet)
and [iPad workspaces](ios/README.md#work-on-ipad).

The [experimental iOS app](ios/README.md) embeds the direct session engine
in a UIKit terminal for ARM64 devices and Simulator. It supports API key setup,
workspace tabs, split panes, file exchange and one live session. Fixture tests
cover the display pipes and provider turns across a saved workspace restart.
The app depends on foreground execution. Subprocesses, voice, document rendering
and device-code login remain outside this build. Physical device signing and
store distribution require separate provisioning.

The [experimental Android ARM64 builds](android/README.md) share a native
executable. The Linux AArch64 executable printed its version on an enforcing
Android 16 emulator but failed to open workspace and audio sockets. The Android
CLI and APK passed emulator checks on Android 9, 11, 16 and 17, including
16 KiB pages on Android 17. Tests cover the CLI shell, PTY, web startup,
PDF rendering, provider setup, session switching, voice and background work.
The APK uses the same login and configuration store as the CLI in a separate
app home. Local fixtures and silent audio exercise the transport. Physical
audio quality, vendor power policies, live accounts and store distribution
remain untested. Local Rust speech recognition and a LibreOffice runtime are outside this build.

## Media and cross-builds

Version 0.99.8c includes session-owned image, audio, video and document
assets, normalized image/page/frame input, audio API operations, local dictation
and playback, and realtime voice with durable handoff to the existing coding
turn/queue owner. Native generated-media, context/replay and voice transport
fixtures pass. The complete production matrix builds with device audio and
native voice backends. LibreOffice is never bundled: host builds resolve a
separately installed runtime, and release artifacts take the commanded engine
(`WITH_OFFICE=0` with `WITH_OFFICE_COMMANDS=1`).
Source builds can probe the compiler and the optional modalities with
`./configure`, which reports what it enabled or disabled and records the result
in `config.mk`.
AV/PDF/audio application cross-linking passes for FreeBSD 8.4/5.1,
OpenBSD 7.9/5.9/3.5 and NetBSD 10.1/2.0, with matching symbols and static
rendering/font libraries. The older SDKs use a static GCC 14 C++ runtime.
macOS ARM64 and Intel AV/PDF/audio applications also cross-link; combining their
executables and dSYMs preserves each original slice's bytes and matching UUID.
These diagnostics exclude Office; cross-linking does not qualify target-OS
execution, physical audio devices or live providers.
Target-OS execution, physical audio devices and live media-provider qualification
are separate from these local fixture and production-build results.

## Voice

Voice supports native Codex subscription calls and public Realtime BYOK.
The opt-in native voice evaluation suite uses synthetic PCM, session-owner
startup framing and working-progress publication. It retains bounded evidence for background
silence, recall, delegation and native turn-taking.
See [the evaluation workflow](tools/voice-evaluation.md) for setup and qualification gaps.
The selected provider supplies credentials and defaults. Native media uses
libdatachannel/libjuice and Opus. Native client delegation is its handoff boundary;
public Realtime handoffs wait for finalized transcripts.

Voice diagnostics are opt-in per owner launch with `--debug`, including resume.
The journal receives media counters and selected turn/context boundaries; normal
launches keep these diagnostic records off. Acoustic attribution remains unproven.

### Requests and progress

Voice requests route directly to the working model with no intermediary reasoning
conversation. Its tools inspect, submit/steer or cancel working-model work and
read earlier voice/working conversation. History reads use verified journal pages,
source labels, credential filtering and explicit continuation for long records.
Structured native read envelopes still dispatch directly, but live native model
selection of those envelopes was not reliable. Missing-context questions therefore
use the existing working model, without an intermediary reasoning conversation.
A synthetic live test delegated once, waited silently and relayed the returned
history result. Public Realtime retains its typed read-only tools.

Working output reaches voice as background context; changing status prompts do not.
Native live updates now use the explicit developer channel and quoted historical
labels. A hardware-free live probe produced speech with the omitted channel and
stayed silent with the developer channel. A follow-up spoken question used the
updated facts. The native live projection sends public messages and state text,
leaving response counters and per-token envelopes in the complete journal.
The reported false bookkeeping transcript has not been reproduced synthetically.
Native state refreshes omit current voice transcripts and internal response-cycle
ticks. Pending public updates coalesce in an 8 KiB recent working window, with
full journal records retained. Background delivery waits for generation and a
quiet tail covering queued/device latency; correlated results remain
serviceable to avoid a native result/turn-completion deadlock. The host window
does not establish provider-side eviction or exact accounting within the required
32k voice context. Those capacity guarantees remain open.

### Filtering and handoffs

A causal host regression exposed raw registered secrets in the outbound inspection
result despite a filtered journal copy. Tool inspection now protects structured
values before serialization and queue clipping. Result delivery filters complete
text before excerpting; store snapshot edges protect partial secret spans.
Native and public fixtures cover escaped credentials and queue, snapshot and spoken
result boundaries while preserving originals. No real secrets or live providers
were used for this test.

Native handoffs now preserve identified partial source from turn creation and
turn deltas alongside delegation text. Final ASR takes precedence; its later
arrival does not re-admit work. Causal regressions cover lost beginnings, unrelated
input exclusion, duplicate creation, mute and source overflow. Idless ASR remains
caption-only, so this does not fully resolve incomplete provider delegations.

Active steering now uses a nonfinal admission update and retains its call until
the incorporating working turn settles. Correlation follows the steering ID across
normal turn completion; preceding output is excluded. Failure before incorporation
has a distinct result. Public Realtime progress no longer schedules a response.
Causal fixtures cover the old speakable admission and public progress trigger,
plus applied, failed and deferred steering. A native commentary receipt still
produced acknowledgement speech in a synthetic probe; that alternative was rejected.
A second probe exercised actual application admission, journal-based outcome lookup
and owner framing: acceptance stayed silent for eight seconds, then the correlated
result and a follow-up answer arrived. The follow-up overlapped result audio; this
qualifies result ordering, not uninterrupted playback or native generation pause.
Voice steering now echoes once in the rollout with its actual text and a saved
label. Instructions delegate work addressed directly to voice and omit routine
acknowledgements, action promises and waiting chatter.

### Initial history and capacity

Native startup supplies the fixed contract as a developer item and a labelled
8 KiB recent-history preview as user data: 6 KiB reserved for spoken dialogue
and 2 KiB for working history. A causal fixture reproduces working bursts evicting
a recent user request from the old shared window; the reserved windows preserve it.
Full records remain in the journal.
Capacity recovery now rebuilds that preview directly from originals under a new
connection identity. The independent summary-model worker has been removed.
Public voice uses the same bounded startup history. Fixtures cover both transports,
secret filtering, preserved accepted work, no extra model connection and stopping
an unchanged startup rejection. Proactive 32k renewal and older semantic continuity
remain open.
Live probes reproduced failed recall from large initial histories despite successful
connection, and proved a developer-item canary effective where session.instructions
was ignored. Local fixtures cover bounded previews and preserved journal history.

### Capture, captions and reconnects

Native microphone and reply media follow continuous streams. The device owns
echo processing and capture privacy; the provider owns conversational turn-taking.
The protocol no longer classifies microphone samples, adds an onset delay or
silently discards reply audio during local speech estimates. The owner regression
compares processed device samples with actual encoder input during quiet and loud
overlap, while checking that playback and RTP state remain intact. The previous
implementation fails that comparison. Mute, packetizer reset, transcript ordering
and result-before-final-ASR coverage remain in the transport suite.

Audio-clock timestamps clear finalized caption previews after ASR corrections
without erasing later text. Caption rows follow the latest words at terminal
width, including narrow and wide-character displays.
Correlated work results use their own readiness check; unsolicited context waits
for open input and playback to settle. Native remote response cancellation and
heard-position truncation remain unqualified. The live service rejects public
cancellation, and text-based control probes did not qualify pause/listen/continue.
The continuous-stream prototype preserved complete replies under synthetic echo
and recognized quiet questions without local cuts. Recognition during simultaneous
quiet speech and echo remains incomplete; physical-room performance is unqualified.

Normal and temporary-service WebSocket closes now use existing reconnection.
Wire tests cover all accepted close classes and retained fatal framing/policy
failures. The historical generic error discarded its close code, so its exact
cause cannot be recovered from the saved journal.

## Storage and recovery

The session owner opens existing native journals through verified checkpoints
and a bounded suffix. Routed IRC records retain connection/conversation identity,
generation, membership, actions, delivery receipts and captured replies. Native
checkpoints retain the IRC directory through canonical event references and
typed activity metadata. Core versions2,3 and4 remain readable; missing activity
stays unavailable until routed observations establish a new recorded range.
Connection-scoped notices use the same routing rules as live observations.
Explicit blocked-goal wait channels use typed records and canonical checkpoint
references. Older blockers without a channel retain an unspecified wait.

### Prepare and convert sessions

Prepared-session native seeding verifies the provisional in-memory journal and
its native semantic projection before adopting provider capture and writer
provenance into a separate owner. It returns derived index-cache bytes at the
verified frontier. The original prepared session stays intact.
The stopped legacy stage now constructs a separate native writer and streams its
index with batch-sized scratch. Semantic/core/provider verification and source
stability precede adoption; existing context control supports cancellation.
Stopped directory cutover retains the original journal, keeps the writer lock
and publishes native selection last. Partial-retention repair stages from the
preserved source. `convert` streams session IDs through bounded parallel workers,
skips locked writers, continues independent failures and reports individual and
summary outcomes. Already-current validation preserves native bytes and rejects
unverified tails. Collection acceptance and full release qualification remain.

### Checkpoints and native creation

The checkpoint access-plan reader can prove a complete seed closure through that
cache without a prefix replay. Publication borrows the I/O owner's matching
cache frontier to prove old and suffix locations against the captured root,
then checks canonical tuples. Stale derived frontiers retain source lookup;
missing old membership or corrupt selected cache rows stop access preparation
before image creation.
Typed native metadata and checkpoint text retain the persisted automatic-retry
override. An absent override inherits configuration; explicit on/off stays distinct.

The native creation backend stages all four files in a private sibling, verifies
complete core/provider access and the acknowledged cache frontier, then publishes
the directory under the existing parent-name lock. Prepared state and callbacks
stay intact until publication. Later parent-sync failures retain the adopted
native owner and report uncertain durability. Empty reserved checkpoint slots
remain unavailable; nonempty malformed images cause recovery errors. Default
session creation uses this production-linked native factory. Existing legacy
sessions retain their format until explicit stopped conversion with `snajpagent convert`.
The converter retains originals and publishes native selection after verified staging.

### History readers

Explicit native history snapshots authenticate their requested canonical prefix
and extend through complete appended batches. Exhaustive replay preserves its
captured frontier during concurrent appends; locked replay retains its strict
source-stability check. Finite pages count expanded reference views toward their
existing byte budget and expose authenticated reverse cursors for forward paging.
Live rendering and asynchronous backfill use copied canonical sequences and
commit boundaries for typed observation without replaying state. Collected native
command output reads its typed half-open sequence range beneath that frontier;
legacy output retains its byte reader, sharing formatting and truncation. Read-only
custody supports proved historical queries
without application reconstruction or checkpoint publication.
Cancelled, corrupt or replaced-source reads preserve the prior accepted view;
missing cache access stays unavailable. Lost provider caches use canonical native
checkpoint admission and the bounded suffix at the writer's acknowledged frontier.
Failure preserves the cache owner and committed core state.

## Known boundaries

Existing sessions keep the code loaded at startup until normal exit/resume.

- Managed child processes cannot be reattached after an agent crash; replay
  closes lost handles.
- Patch validation precedes installation, but multiple file replacements are
  not an all-files power-loss transaction.
- Linux and macOS PTY support share one capability-gated implementation.
  [Qualification](QUALIFICATION.md) records tested configurations and outstanding
  platform and live-provider coverage.

Use `make check` for existing local regressions, `make sanitizercheck` for
ASan/UBSan, and `make sizecheck` for informational source counts.

For controls see the [manual](snajpagent.1). For implementation decisions see
the [design map](design/README.md). To reproduce a check, use the
[build and test guide](CONTRIBUTING.md).
