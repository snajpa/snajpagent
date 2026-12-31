<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Qualification ledger

Match evidence to the exact version, target and build options. To run tests
on a checkout, see [Contributing](CONTRIBUTING.md#choose-a-test).

- **Release:** [0.99.13](#09913-release-checks), [0.99.12](#09912-release-checks),
  [0.99.11](#09911-release-checks), [0.99.10](#09910-release-checks),
  [0.99.9](#0999-native-regression-scope),
  [kernel baselines](#download-page-kernel-baselines).
- **Interactive use:** [workspaces](#development-vim-workspace), [terminal panes](#standalone-terminal-panes),
  [transfers](#native-terminal-transfers), [jobs](#pinned-commands-and-monitor-controls),
  [bundled commands](#bundled-command-tools), [Windows clients](#windows-machine-clients),
  [IRC](#irc-server-capacity-and-rejection), [voice](#opt-in-native-voice-evaluations).
- **Record results:** [release checks](#release-qualification),
  [documentation](#documentation-and-current-source-coverage),
  [source archives](#source-archive-evidence), [evidence layout](#evidence-bundle-layout).

## 0.99.13 release checks

The December 31 preflight at `47d25b44` built all 18 executables and their
debug symbols. Checks covered the selected audio backends, BusyBox settings
and licenses, SSH, VNC and SPICE on all targets, IPMI on 11 and ripgrep on
12. BSD checks covered builds and artifacts only. The macOS fixture suite
passed.

- **Linux x86-64.** All nine SPICE tests passed with QEMU. They covered two
  consoles, screen updates, input, ISO boot and ejection, and WebDAV channel
  setup. File operations used a separate fixture. Both WireGuard roles
  exchanged packets and removed their interfaces and routes in isolated
  network namespaces.
- **Other Linux builds.** QEMU user mode ran the version and help commands,
  a BusyBox shell pipeline, grep and ripgrep on AArch64, ARMv6, i686,
  POWER8 and RISC-V. All six Linux builds linked statically.
- **macOS.** The arm64 and universal builds ran on Apple Silicon. All three
  builds had matching debug UUIDs. The universal build passed loopback tests
  for SSH host keys, commands, SFTP and direct and SSH-backed VNC. Intel
  execution and live macOS WireGuard interfaces remain untested here.
- **Controllers and TLS.** Linux x86-64 and universal macOS passed IPMI,
  HTTPS and IRC TLS tests. OpenIPMI and pyghmi simulated controllers.
- **Windows.** Both PE files imported only system libraries. The x86-64
  build passed six [machine tests](#windows-machine-clients) and four IRC
  TLS tests under Wine.

## Windows machine clients

At `47d25b44`, x86-64 and ARM64 cross-builds linked. The x86-64 executable ran under
Wine against a local provider fixture. Tests covered BusyBox pipelines,
session aliases, policy switches, pinned SSH commands, a changed host key,
binary SFTP copies, VNC screenshots and clicks directly and over SSH,
private files, IPMI power status and control refusal. With control enabled,
the simulator handled power changes and a one-time network boot. A console
test exchanged Serial-over-LAN input and output and exited with `~.`. QEMU supplied
a loopback SPICE display, keyboard, USB CD and WebDAV channels. Separate
WebDAV tests exercised reads, writes, interruption and withdrawal. OpenIPMI
answered LAN and LAN+ suite 3 queries; pyghmi answered suite 17.

Run `python3 tests/windows_machines.py /path/to/snajpagent.exe` with an
isolated Wine prefix. The complete run needs Python 3.11 or newer, a non-root user, OpenSSH,
pyghmi and `SNAJPAGENT_TEST_QEMU` set to a SPICE-enabled QEMU executable.
For temporary directories on Wine's C: drive, set `WIN_TEST_DRIVE=C:` and
both `WIN_TEST_ROOT` and `TMPDIR` to the absolute path of `$WINEPREFIX/drive_c`.
Native Windows, ARM64 execution and physical management controllers remain
untested.

## 0.99.12 release checks

The December 30 preflight at `6cf096b0` built all 18 executables with their
debug symbols. Checks covered the selected audio backends, BusyBox settings
and licenses on all targets, ripgrep on 12, and IPMI on the nine Linux and
macOS builds. Windows and BSD had build and artifact checks only. See the
[bundled command tests](#bundled-command-tools) for the earlier platform
comparison. These checks do not establish minimum OS versions.

- **Linux x86-64.** All seven command tests passed. The two WireGuard roles
  exchanged packets in disposable network namespaces and removed their
  interfaces and routes. All nine SPICE tests passed with QEMU, including
  two consoles, timed display updates, input, ISO boot and ejection, and
  read-only and writable WebDAV channel setup. The file tests used a local
  WebDAV fixture. Guest file transfers and other SPICE platforms remain untested.
- **Other Linux builds.** QEMU user mode ran the version and help commands,
  a BusyBox shell pipeline with awk, a separate grep invocation and a ripgrep
  file search on ARMv6, AArch64, i686, POWER8 and RISC-V. The emulator could
  not re-execute a foreign binary through `/proc/self/exe`. Native x86-64
  ran the combined pipeline with grep. All six Linux builds linked statically.
- **Mac builds.** Apple Silicon ran the arm64 and universal executables with
  an isolated `PATH`. Both passed the command tests and arm64 signature
  checks. The executable and debug UUIDs matched for all three builds.
  Loopback tests on the universal build covered SSH commands, terminal
  resizing, SFTP transfers and direct and SSH-backed VNC. Intel execution
  and live WireGuard interfaces on macOS were outside these checks.
- **IPMI and TLS.** A loopback controller answered the documented power query
  with the example profile in `config.d`, LAN+ cipher 17 and a test account.
  Linux x86-64 and universal macOS ran IPMI command, policy, console, HTTPS
  and IRC TLS tests. On Linux, an OpenIPMI simulator answered LAN and LAN+
  queries. On macOS, a pyghmi simulator handled power and boot changes and
  Serial-over-LAN. No physical management controller was involved.
- **Workspaces.** A local provider paused a reply while a Vim pane attached.
  The pane received the rest of the reply and synchronized a new draft.
  Classic reattachment, history observers, terminal transfers and the
  provider-free practice session also ran on macOS.

These tests used local fixtures. Live-provider voice evaluations and physical
audio tests were not run for this release.

## Bundled command tools

On December 30, 2026 the [toolbox comparison](design/toolbox.md#executable-size)
covered all 18 production targets. Each image built with its debug companion,
BusyBox configuration and license notices. Linux stayed static. The BSD
binaries retained the same shared-library dependencies as the baseline.

- Linux x86-64 and macOS Apple Silicon ran the command tests, including
  archives, filename quoting, an isolated PATH, nested lookups, ripgrep
  ignores, JSON and error codes. A local provider exercised `exec_command`,
  a pinned job and switching to `/bin/sh` with competing host commands.
  Apple Silicon also ran the universal image's command tests.
- The Linux Nix development shell built the minimal client with and without
  bundled commands. BusyBox awk evaluated `sqrt(81)` with audio disabled,
  a profile that previously failed to link without the math library.
- QEMU user mode ran searches and pipelines on the other five Linux builds,
  including ARM1176 and Pentium II. A file search reproduced an illegal
  instruction with Rust's i686 libraries. The i586 libraries passed the same
  search on Pentium II and III.
- Wine ran the x86-64 Windows image, including agent commands through a
  local provider, a nested shell, a competing host command, gzip tar
  creation and extraction, `find | xargs grep` and the expected 127 status
  for unavailable `rg`.
- The Android NDK linked the 368-entry toolbox including ripgrep into an
  API 28 arm64 test executable. The full Android app and device were outside
  this check.

Native execution of the Intel macOS, BSD and Windows targets remains separate
from cross-build and emulation coverage.

## Opt-in native voice evaluations

Run the [native voice evaluation suite](tools/voice-evaluation.md) before a
release or a substantial voice change when live-provider evaluation is authorized.
The suite uses session-owner startup/context framing and working-progress
publication with fresh synthetic journals. It retains scenario results, transcripts
and media timing for review.
Ordinary `make check` exercises its offline assertions without provider access.
Live evaluation requires explicit opt-in, configured credentials and synthetic
speech fixtures. A passing scenario does not qualify native generation pause,
physical-room acoustics, public Realtime or working-model execution.

## Native sender-report clock

The hardware-free owner test sends real Opus through two local RTC peers. Capture
continues during a 350 ms sender stall and a one-second forwarding mute. Removing
only source-clock publication reproduces a 343 ms sender-report error; the corrected
owner keeps the observed error below 1 ms in the recorded Mac run. Packet sequence
and source positions remain independent of sender-report timing. Backend coverage
checks snapshot contention, partial reads, counter wrap and muted capture.

The first prototype paired callback arrival with the block end, while capture
positions identify the first sample. Two configured-provider calls with that phase
produced no user captions. After correcting the reference coordinate, one call
recognized all three retained questions; an unchanged repeat recognized only one.
The control without clock publication returned three captions with recognition
errors. These calls do not establish recognition improvement or a causal provider
phase effect. A permanent snapshot test checks the first-sample reference.

Each provider call confirmed client-requested closure. The first runner failed in
report formatting after retaining the journal, so its CLI exit code is unavailable;
the other four calls exited zero. Local timing coverage establishes the report-clock
repair, not native recognition reliability, the original two-minute hang or physical
audio behavior.

## 0.99.11 release checks

The preflight build produced executables and debug symbols for all 18 targets.
Linux x86-64 ran natively. The other five Linux binaries ran under QEMU user
emulation. Checks covered version, help, built-in SSH help and static linkage.
On Apple Silicon, the arm64 and universal binaries passed signature checks
for the arm64 slice and ran version and remote help. All Mac executable UUIDs
matched their debug symbols. Intel macOS, Windows and the BSDs had build and
artifact checks only. These checks do not establish minimum OS versions.

- **SSH and VNC.** The macOS loopback fixtures ran with host client tools
  unavailable. They checked server key pinning, command status, login reuse,
  SFTP copies in both directions, named services and an interactive terminal
  with resizing. VNC tests covered direct and SSH connections, desktop images,
  input and authentication. The SSH fixture used an independent OpenSSH server.
- **WireGuard.** The portable Linux x86-64 client and server each exchanged
  packets with a Linux kernel peer in isolated network namespaces. Tests
  checked handshake status, repeated startup and interface and route removal.
  On macOS, profile parsing ran without opening a live utun interface. Both
  backends require privileges to configure the interface and routes.
- **SPICE.** The portable Linux x86-64 build passed nine console tests with
  QEMU. They covered two live consoles, timed updates, keyboard and pointer
  input, ISO boot and ejection, and read-only and writable WebDAV channel
  setup. File operations ran against the local WebDAV fixture. File transfers
  through a guest WebDAV service remain untested. Other targets had no live
  SPICE guest test.

Native macOS fixture runs used local providers and included Vim editing,
workspace recovery, session selection and terminal transfers. Live-provider
voice evaluations and physical audio tests were not run for this release.

## 0.99.10 release checks

The macOS fixture runs exercise the lean native build with local providers,
including session recovery, goal inspection, hosted IRC routing and terminal
input. The provider-transport regression covers steering during `list_goals`.
The hosted IRC resume test checks the new channel membership and delivery
acknowledgement before saved goal work continues. The runs combine sections
of the check recipe with focused reruns after repairs. Linux-only process
checks and tests gated on optional build features fall outside this scope.

Separate media tests on macOS and Linux check the FLAC writer against the
installed FFmpeg libraries. They cover the encoded sample count, exact PCM
round trips, cancellation and output bounds. The cross-build checks include
32-bit Linux seek limits and the OpenBSD 3.5 echo filter. Compilation does not
establish runtime behavior on those systems or a minimum working kernel.

Live-provider voice evaluations and physical audio tests were not run for
this release. Earlier measurements below apply to the builds they describe.
The resident voice builds require separate model assets. The release includes
per-target dependency notices for Linux x86-64 and all three Mac downloads.

## 0.99.9 native regression scope

Release preparation uses a native Linux x86_64 executable with workspace VM,
audio/video file decoding and PDF support. Device audio, RTC and Office are
disabled in this test build. The fixtures use loopback providers, real child
processes and terminal/IRC connections to exercise storage, command ownership,
recovery, transfers and user controls. Native-context owner-frame integration
is skipped because the required device/RTC capabilities are absent.

The native fixture gate passes across the complete check recipe, combining
retained native runs with focused reruns of repaired fixtures. Capability skips
remain outside the passing scope.

Compiler regressions cover monitor-setting comparisons with 32-bit `long` and
the PPC musl terminal-resize request encoding. The corrected units compile with
the ARMv6, i686 and PPC64LE production compilers. Native configuration, workspace
wire, portability and style checks pass after these portability corrections.

The prompt-field regression compiles the actual bounded length scan as C99
without `strnlen`. Native execution covers empty, exact-bound and over-bound
values, including an unterminated buffer ending at the scan bound.

The workspace-send wait probe compiles its actual event wait with the portable
socket API declarations and without POSIX poll types or constants.

The frontend-history directory-open probe compiles both directory acquisitions
against the portable descriptor helpers used for legacy BSD path tracking.

These checks cover the native test executable and its enabled features.
Physical audio devices, live providers, native Windows desktop rendering and
execution of each production binary on its target OS have separate scope.
The platform and feature records below retain their original build and runtime
coverage; production cross-compilation supplies build evidence for each target.

## Mosh transfer batching and paste demultiplexing

The permanent remote-terminal fixture transfers a 4 KiB incompressible file
through retained title state and checks landed-byte integrity, protocol
non-leakage, post-transfer input, clean exit and the bounded DATA-frame count.
With a 100 ms terminal-input delay, the exchange uses 54 acknowledged title
messages rather than the prior implementation's 70. The prior implementation
fails the permanent frame-count regression. This measures title exchanges in a
controlled relay, not throughput on an arbitrary lossy network.
Four timing runs in before/after/after/before order measured 14.51 s and
14.41 s before the change and 11.04 s and 11.04 s after it. The same runs
retained exact file bytes and the 70-to-54 title counts; this is controlled
fixture evidence, not a WAN benchmark.
The implementation keeps 120-byte checked title frames and 256-byte
workstation input bursts while using 512-byte Mosh download source blocks.
The same fixture covers a nested wrapper receiving bracketed paste that contains
protocol-looking text after drop ownership release; the text must reach the
child literally. All 49 Linux remote-terminal cases pass with the lean
workspace-enabled fixture, including stock Mosh, retry, cancellation, timeout,
resize and paste checks.

Full-capability receiving builds pass the affected native suites. Counts below
include the reported capability skips; a skip is outside the passing scope.
Stock Mosh is available on the Mac and lean Linux receivers. Three supplementary
cases on each transfer 4 KiB incompressible files in both directions, including
editable-draft preservation during file drop and initial file drop.

| Full-capability target | Remote terminal | Upload client | Download client | Paste display | Login storage |
| --- | --- | --- | --- | --- | --- |
| Linux x86_64 | 49 tests, 5 skipped | 14 tests, 4 skipped | 22 tests, 5 skipped | 1 passed | 4 passed |
| macOS ARM64 | 49 tests, 2 skipped | 14 tests, 6 skipped | 22 tests, 6 skipped | 1 passed | 4 passed |

Two matched delayed transfers per implementation also reduce observed application
family allocation calls, requested bytes and out-of-line copy calls and bytes.
The tracing includes the transfer's libc allocation/copy entrypoints and child
process lifetimes. Compiler-inlined copies, other entrypoints and kernel copies
remain outside that measurement.

## Standalone terminal panes

Native Linux and macOS fixtures compare the actual standalone and workspace
terminal cells, including blank-cell attributes, colors, Unicode graphemes and
cursor position. Matched cases cover the configured prompt, wrapped editing,
resize sequences, unequal mirrors, completed Markdown and every configured
activity-animation frame. The workspace retains its separate navigation row.

Controller and terminal fixtures exercise independent owner lifetime, exclusive
attachment, draft and undo transfer, private-route recovery, ordered command
receipts, backpressure, frontend loss, explicit detach and shutdown. Allocation
failure controls cover parser state, prompt ownership and journal decoding.
The prior production paths fail the corresponding permanent regression controls.

Four matched two-pane save/detach samples include the complete observed
application process family, including the additional frontends. Allocation count,
requested bytes and observed out-of-line memcpy/memmove calls and bytes all
improve over the same frozen baseline workload. No tracked allocation fails or
remains unfinished, and all observed application processes exit. These shared-host
samples do not measure quiet latency, compiler-inlined copies or kernel copies.

Linux and macOS receiving gates pass on the combined full-capability builds,
with scoped follow-ups for late test and tooling failures. The Mac owner helper
now refreshes discovery after its first terminal read. Configure tests restore
the terminal-header override after incompatible-ABI probes; Linux native probes
use the actual dependency headers. The closure checker accepts a native Mach-O
executable linked only to Apple system libraries and still rejects external
runtime libraries without the required provider dependencies. Original failed
runs remain recorded; these results combine the complete runs and follow-ups.

Physical audio devices, live providers and native Windows desktop rendering
remain outside these fixtures. Windows retains its existing direct-session
implementation.

## Pinned commands and monitor controls

Linux and Mac native-owner tests exercise full PTY input/output, bounded redacted tails,
explicit resume hooks, durable stop aliases, live attachment without duplicate
execution, compaction visibility, read-only refusal and private-output-file
validation. Native checkpoint tests reconstruct saved command definitions.
The monitor PTY suite covers sorting, reverse order, field movement and visibility,
help, kill selection, delay, width, highlighting, color, command detail and saved
configuration precedence. These tests use local providers and real child processes.

Matching ordinary-command probes preserve copy counts and bytes while reducing
allocations. Store replay and checkpoint probes retain their prior allocation and
copy totals. These scoped comparisons do not establish whole-application latency
or platform-wide performance guarantees.

This file records test coverage and outstanding platform and provider checks.
Static inspection, local loopback tests, target-platform execution and live-provider
runs each cover different behavior. Report the actual scope of each result.

The [2026-10-01 regression audit](design/regression-audit-20261001.md) maps the
32 audited development commits to their permanent tests and records coverage additions.

Credential-recovery PTY fixtures exercise the production authentication path with
local HTTP providers. They verify switching away from an invalid endpoint-bound
login during a failed turn and after session resume, plus explicit credential
reload. Each case asserts one completed original turn, the selected provider's
actual request and credential, and no duplicate prompt or credential in the journal.

Blocked-goal fixtures exercise real model tool calls and terminal output against
a local provider: required wait destinations, operator/IRC/timer/process/external
labels, resume/context restoration, goal listings and independent timer scheduling.
Store checks cover checkpoint preservation, invalid destinations and old records
without a wait channel. Vim transcript projection retains the destination and
redacts the blocker text through its ordinary source mapping.

## IRC server capacity and rejection

The ordinary IRC suite registers and joins 1,024 remote clients alongside the
host's local identities, verifies all 1,026 names, checks PONG on every socket,
rejects socket 1,025 with an explicit
server-full error, and reuses a released slot. Replay checks retain membership
across three 1,026-member endpoint histories. Error fixtures cover bound and
legacy pre-registration rejection, retry notice deduplication and handshake state.
Renderer coverage distinguishes connecting and disconnected/retrying prompts.
The socket fixture raises its own descriptor limit to 4,096 where supported.
Native terminal fixtures verify visible rejection, recovery without repeated
notices, and nickname completion beyond the legacy 4,096-byte cached snapshot.

## Native-storage workspace integration

Active-turn compaction after an IRC summary is covered in both legacy and native
storage before and after resume. The regression reproduces an absent compaction
steering snapshot being treated as a mismatched response snapshot; response builds
continue to reject altered steering text.

Full Linux PTY report tests exposed stack exhaustion during native catalog opening
on musl worker threads. Admission state and journal-tail scan buffers use owned
heap storage; the reader fixture also exercises catalog opening on a 128 KiB stack.
The parallel CLI conversion cases also reproduce small-stack exhaustion in the
full Linux build. Provisional creation, conversion and replay states now have
heap lifetimes; the same tests cover independent lock/failure outcomes, retained
originals and read-only inspection of already converted sessions.

The conversation-tab regression reproduces a rejected send arriving after a tab
switch. Input restoration uses the captured originating tab and preserves the
newly focused tab's draft.

The converted-tool PTY regression preserves original JSONL bytes, opens the native
history, changes verbosity, searches across a 5 MiB output page and verifies secret
redaction. It reproduced missing converted previews and slow initial loading.
An isolated Mac fixture opened in 39.874 seconds before batching, 30.091 seconds
after provider-row batching alone, and 0.299 seconds after reverse history batching.
These are local fixture timings, not live-session or network latency measurements.

Empty native panes reach their logical start; inline commands remain visible and
survive workspace resume. Store and reader coverage retains exact pagination,
callback pause/cancellation, corrupt/missing source and sparse-membership checks.
Native context oracles compare canonical reconstruction with checkpoint admission,
including unavailable old dependencies and atomic rejection. Conversion CLI tests
cover locks, interrupted publication, corrupt tails and retained originals.

## Development Vim workspace

Pager fixtures cover continued provider work and exactly-once catch-up after a
nonzero pager exit, as well as missing executables, interruption and resize.
Native terminal fixtures cover suspend/reattach with the external job retained.

History offset fixtures cover coordinates above 4 GiB, the signed 64-bit limit
and overflow rejection. The ARMv6 compiler reproduces the two original signedness
errors and accepts the corrected reader and transcript translation units.

The optional workspace and classic conversation tabs are development features.
Native macOS/Linux fixtures cover session creation/resume and controller ownership,
saved workspace layouts, independent drafts, command reports, IRC channel/query
privacy, stale-route recovery, history navigation/search, mouse selection and
clipboard publication. WITH_VM=0 builds retain classic conversations and the
remote wrapper. Restored drafts and uncertain IRC submissions require explicit
user action; the fixtures assert provider requests and recipient deliveries.

The Windows x64 executable passes five real direct-engine cases through Wine 10:
priority /fast, an actual local HTTP request, retained later typing, resume,
startup failure, workspace loss and joined cancellation during a held request.
Three full workspace cases exercise hiding a live engine, shared split drafts,
explicit quit, single-engine restrictions, explicit session resume and startup
failure recovery, plus history-search wakeups with a live engine and before
explicit engine startup after workspace resume. The Windows workspace-storage C suite and console-key cases
also pass. Regression witnesses cover held-directory reopening and Escape events
with no translated character. The runner maps private fixture directories to a
drive and owns/restores its Unix PTY raw mode. Wine inserts line breaks within
ANSI output; shutdown checks remove those bridge line breaks to check complete
escape-sequence emission. These results establish lifecycle/input behavior, not
native Windows desktop rendering. Broader Windows/base-suite qualification remains open;
the Wine base run stops in an unrelated command-quoting assertion.

The stored-login CLI fixture reproduces the credential-privacy error from
[issue 1](https://github.com/snajpa/snajpagent/issues/1) with the original Windows
state-directory handle. The corrected reduced-feature Windows x64 build passes
under Wine 9, including a Unicode profile path, an absent auth directory,
legacy and method-specific credential files, saved-login reuse and logout.
The fixture also checks expired credentials, endpoint binding and invalid token
contents without provider requests. Linux coverage verifies rejection of
nonprivate state, auth-directory and credential-file modes. These checks do not
qualify native Windows 11 desktop behavior or the report's live-provider execution
wait.

Actual SSH/Mosh × Screen/tmux reconnect cases preserve the same workspace/owner,
two panes and a newer draft after transport loss. An explicit upload retry
retains exact UTF-8 file bytes and submits one prompt with its attachment.
Separate transfer tests cover resize, provider output during a picker and picker
exit when the transport dies. Native macOS clipboard integration verifies the
actual pasteboard, alongside isolated protocol/receipt/cancellation fixtures.

A 2 GiB synthetic journal on Linux opened/navigated in approximately 0.8–1.4 s
with approximately 13 MiB RSS. A full cold search took 358 s and cancelled in
7 ms; navigation cost and whole-journal search cost have different scope.
A permanent 128 MiB PTY regression checks live output in another pane during an
active history search, cancellation, tiny-terminal resize and an unchanged
stored source. It reproduces stale output with the shared reader and passes with
separate page/scan readers on macOS and Linux. With the same 2 GiB Linux source and a live
pane receiving 300 KiB, completion painted during the scan in 297 ms. Canceling
took 5 ms; shrinking to 3x18 and restoring the panes took 57 ms from cancellation.
Observed workspace RSS was 23–33 MiB during these steps. A subsequent two-second
idle interval had zero CPU ticks and zero terminal output. Both stored journals
retained their size and modification time. Existing search, navigation, selection,
anchor, controller and frontend cases also pass; the report suite passes across
four cases and its corrected legacy-snapshot consumer.
A full FreeBSD executable built against the 8.4 SDK passes twelve launch,
fifteen native-owner and nineteen controller cases on FreeBSD 14.5-RELEASE-p1.
All sixteen frontend cases pass across the suite and a corrected legacy-snapshot
case. The launcher covers exec failure and explicit retry, independent process
groups, signal-mask restoration, temporary PTY modes and owner lifetime.
All eighteen production profiles compile at revision `20b94173`: Linux x86_64,
AArch64, ARMv6, RISC-V64, PPC64LE and i686; macOS ARM64, x86_64 and universal;
Windows x86_64 and ARM64; both FreeBSD profiles; all three OpenBSD profiles; and
both NetBSD profiles. The copied executables' SHA-256 hashes match their successful
build records, and the target set matches `PROD_TARGETS`. This qualifies compilation
at that revision; runtime coverage remains the platform-specific scope above.
These development artifacts are separate from a release-matrix receipt.

The full macOS ARM64 and Linux x86_64 development installations at `7277eb5f`
also pass workspace restore/navigation, query/channel panes and cross-session
addressing. The installed Linux binary passes clipboard and upload reconnect
checks through all four SSH/Mosh × Screen/tmux paths. Separate `WITH_VM=0` builds
at that revision pass all twenty-one classic IRC query cases on each host and
report the disabled frontend when invoked with `vm`.

## tmux transfers and paste display

Permanent real-tmux fixtures place the multiplexer between the workstation
wrapper and agent and verify both file directions, exact bytes, receipts, clean
pane history and subsequent input. Cases include incompressible 64 KiB files,
a 10x48 terminal with another writing pane, cancellation of 2 MiB files, ambiguous
clients, client detach/reattach, local wrapper placement, dropped files, model
send_file and stock Mosh. Loopback OpenSSH includes remote tmux. Foreground tmux
servers and Linux pidfd tracking constrain teardown to fixture-owned processes.
Private server homes and disabled paging keep operator configuration and pagers
out of transfer and subsequent-input checks, matching the raw-PTY fixtures.
Loopback SSH likewise supplies each agent its private home and disables paging,
including inside the remote tmux pane.
Small panes wait for the attached-state prompt and verify retained bytes, rather
than requiring the entire listing banner to fit in their viewport.
Mac native tmux execution and arbitrary nested tmux/remote-wrapper chains remain
unqualified. These fixtures do not test desktop drag gestures or live providers.

The paste-display PTY fixture sends a complete bracketed paste and no subsequent
key until its final text is visible. It covers short, multiline UTF-8 and long
input, directly and through the native workstation wrapper. The installed
52200a9d baseline reproduced missing redraws; the fix renders at paste completion.

## 0.99.8c voice scope

The provider-transport and native-PTY fixtures cover command-report observations
across keyboard paging, interface input, pager failure and disabled paging.
They also exercise context handover, caption accumulation and the shared voice/UI
command path. The context suite covers cached request prefixes, retained retry
notices and old-checkpoint reconstruction across repeated compaction.

Target-device and live-provider voice checks remain outstanding for this version.
Long-session voice continuity and recovery against live providers remain
unqualified by these hermetic results. Earlier platform observations retain their
recorded source revisions and do not qualify a newer executable automatically.

## Source-archive evidence

The repository provides these existing checks. `make check` runs unit, CLI,
terminal and source checks; bundle collection and matrix aggregation are
separate opt-in tools:

| Gate | Evidence produced inside this tarball |
|---|---|
| `make depscheck` | rejects undeclared vendored dependency source/header drift and Jansson/libcurl include drift |
| `make portabilitycheck` | verifies that PTY support is capability-gated for Linux and macOS |
| `make depclosurecheck` | validates dynamic libcurl/Jansson linkage and backend evidence, or uses ELF program headers and dynamic entries to prove that a fully static Linux executable needs no runtime libraries; provider fixtures verify its provider capability |
| `make evidencebundle` / `make evidencecheck` | collects and validates a JSON evidence bundle for one concrete host, including source audits, dependency closure, and PTY terminal evidence when a fixture binary is supplied |
| `make evidencetoolcheck` | exercises the single-bundle and matrix-evidence checkers against generated valid and invalid bundles, including path-escape, missing-record, duplicate-platform, version-mismatch, and extra-platform cases |
| `make evidencematrixcheck` | validates a supplied final set of external per-platform bundles for required platform coverage, unique platform ids, consistent versioning, terminal evidence, and live-provider evidence |
| `make sizecheck` | reports source/test line counts and the largest production file, with no thresholds or line-count failures |
| `tests/test_provider_transport` | exercises the real libcurl create/count/compact transport against a local loopback HTTP server |
| `tests/test_tools` | checks POSIX command interruption with blocked or ignored parent SIGINT through pipes and PTYs, preserving the parent's signal state |
| `tests/test_token_preflight.py` | verifies exact API-key token preflight, tool continuation, resume and count-endpoint authentication failure through the production CLI |
| `tests/pty_*.py` | exercises the interactive terminal composer, live resize, suspend/continue, and TERM/width fallback behavior through a PTY on the current POSIX host |
| `tests/test_command_pager.py` | exercises command reports and aliases through a capture pager in a six-row PTY, combined reports, retained history and queue rows, active-turn paging, template overrides and direct-output fallback; checks real less navigation after resize and physical screen contents over stock Mosh when those programs and GNU screen are installed |
| `tests/test_session_status_protocol.py` | production CLI against version 2/3/4 owner sockets: fragmented replies, legacy busy replies, malformed/closed/stalled queries, shared deadline, status grouping, stored counts and unchanged journals |
| `tests/test_session_states.py` | exercises real attached/detached/stored states, read-only status queries, short selectors, status/recency ordering, the default 10 stored rows, explicit counts including zero, invalid operands, and complete resume/slash lists |
| `tests/test_upload_client.py` | exercises ten terminal-upload PTY cases on Linux x86-64, including pinned Go trzsz client binary/text multi-file transfer, rollback after invalid image preparation, synthetic protocol failures and terminal recovery; GUI drag and nested SSH are not exercised |
| `tests/test_store` | exercises cleanup of exact crash-left upload staging on session resume and deletion, retention of existing media, and refusal of unfamiliar symlink leaves |
| `make tmuxcheck` | asserts the rendered screen/scrollback for deterministic streaming, Markdown enabled/disabled overrides, status, wrapping, steering, resize, queue, durable-text, and instruction-discovery scenarios, then runs one production IRC server plus two production clients against loopback fake Responses endpoints and checks bidirectional Markdown-rendered chat, three-agent model traffic, durable attribution, verbosity, color, peer leaves, and exact cleanup; `make check` runs it whenever tmux is installed |
| `make terminallivecheck` | runs the fixed vpsAdminOS 6.12.95 real-work prompt through the configured default provider in a 52×18 tmux, serializes checks using the same config file, and compares rendered public text with durable response events and `AGENTS.md` metadata |

The PTY implementation is now compiled through a single `SNAJPAGENT_HAVE_PTY`
capability surface. Linux uses `<pty.h>` and macOS uses `<util.h>`; runtime PTY
behavior then uses the same `openpty`, `ioctl(TIOCGWINSZ/TIOCSWINSZ)`,
controlling-terminal, immediate-run, yielded-run, and `write_stdin` paths.
The tmux layer complements those raw-PTY checks by interpreting cursor movement,
erase, wrap, and resize sequences as a real terminal does.
## Duplex voice processing

The audio-enabled `tests/test_provider_transport` suite feeds the real device
callback without opening hardware. A delayed, reflected copy of actual rendered
samples models linear speaker echo; an independent two-tone signal models
near-end input. The test measures echo-energy reduction and retained near-end
amplitude/correlation, adapts varying callback sizes, and checks partial-frame
discard and filter reset across mute/unmute. It also exercises real Opus
decoding, packet loss/reordering and the local RTC round trip. The round trip
checks received packet timestamps against callback sample positions across a
mute interval and discarded partial input, with no packets forwarded while
muted. Capture tests also cover partial reads and sample-counter wrap.

`tests/test_audio_backend echo-residual` passes quiet microphone samples through
the duplex callback with no rendered reference and checks that every sample
is preserved at the normal one-frame delay, including across an echo-state reset.

`test_echo_path.inc`, included by the acoustic transport group, checks cold
acquisition before a warmed filter can conceal the failure. An unknown
1,457-sample delayed reference must fall below one tenth of input error energy
within the measured 200–400 ms interval. The old library leaves a ratio of
0.83983; the fitted candidate passes. Separate/in-place input and reset reuse
cover three frame/rate geometries. Existing two-tap and independent-input checks
protect near-end speech and continued multipath adaptation.
A disappearing-path case removes echo while playback continues, then restores it.
The baseline adds reference energy to the silent microphone before its emergency
reset. Comparing the absent-path model through normal background validation
eliminates that added tail and still acquires the restored echo. A byte-exact
replay of a failed inspection conversation also locates the extra speech
detections in the filter output after microphone input became zero.
The separate `--voice-cold-start` invocation runs before any FFT plan can be reused.
It catches runtime plan benchmarking: on the native QA CPU, patient plans took
about 6.0 and 5.4 seconds for the frame and estimator transforms; estimated plans
took about 9 and 4 ms. Its one-second test bound leaves scheduling headroom.

The normal-CLI `cold-echo` case feeds actual rendered output back at a fixed
fixture delay and coefficient. It verifies the complete feedback equation,
one recognition/voice decision, zero pauses and exact contiguous reply PCM.
The old path produces seven voice decisions and fails this oracle. The
`quiet`, `quiet-echo` and `quiet-pending` transcription cases use generated
low-level speech, real capture/DSP/detection and local HTTP peers. They check
freshness, cumulative upload bytes and explicit playback disposition. Restoring
the postfilter misses the quiet echoed input; omitting the acoustic state reset
misses the quieter pending-input fixture. These tests contain no private recording
and do not establish recognition quality from their fixture transcripts.

Selected retained-recording controls also pass quiet barge-in with linear
capture. The former cumulative local decode omits a quiet continuation from an
8.416-second source; the existing configured recognition route returns both
questions from identical PCM. Source-identified local windows recover that
continuation after the first successful decode. The complete source remains
unconsumed until semantic completion or the correlated owner receipt.
Permanent CLI controls cover a held stale answer, a quiet correction, an open
input and a continued work request with original source and paraphrase on the
working HTTP request. Cancellation before the first decode retains the cumulative
source. Empty corrections, mute/off and delayed provider receipts have separate
controls. Long-idle first-window recognition, typing, physical-room behavior and
original native-voice recognition remain separate qualifications.

The opt-in full-owner evaluator accepts resident profiles with a separately
configured recognizer. Stored-login checks require an explicit credential-state
root, preserve provider names and read only their newly created synthetic
session. Offline regressions cover literal-key rejection, cross-session rejection,
silent admission, complete generated audio, missing tails, gaps and repeats.
The working service remains synthetic and the physical device remains file-backed.

The resident owner `idle` case retains 35 seconds of digital silence before the
prepared recall question. It checks full-prefix recognition, one pending-status
reply and complete contiguous output. Direct answers and source-correlated status
queries are accepted. Offline controls reject early recognition or speech,
rewritten source, missing or duplicate replies and stale work results. The fixed
scenario does not establish physical-background recognition quality. One configured
Mac run passed with one recognition and one voice decision; its complete
311,040-frame synthesized output reached the file backend byte-for-byte.

Resident paused-reply controls cover an accepted submission, a refused target,
resuming an old answer before reporting a work result, and a read used only to
resume audio. Accepted/refused baselines strand the correlated terminal result;
the corrected scheduler separates reply wakeups from background updates and
preserves action permissions. These provider-transcription fixtures check exact
source uploads and retained PCM. Direct-callback/local-recognition inspection
controls exposed the separate absent-path defect. After its correction, resume
and replacement controls complete without extra activity; cold echo and quiet
doubletalk controls also pass. Physical-room behavior remains unqualified.

The resident owner `barge` case checks quiet generated speech during an answer,
complete source identity, actual nonzero near/render overlap, explicit model
disposition and exact retained-media segments. Offline mutations cover an
overlapping insertion window without overlapping speech, stale or absent
disposition, lost or repeated tails, altered source and incorrect feedback.
Read-only inspection calls remain separate from work submissions in the owner
cases. This evaluation changes no product audio thresholds or provider defaults.

Matched Mac callback observations measure roughly 68–70 microseconds per 20 ms
frame during echo, versus 41–42 microseconds for the old failing path. Idle input
is faster. The optimized candidate preserves all PCM bytes from the preceding
functional candidate. Scoped native allocation/copy counters observe zero
callback allocations and lower copy traffic; one-time device initialization uses
about 270 KiB more requested storage and fewer allocations. These measurements
exclude operating-system allocations and do not establish Linux inference speed.

`tests/test_audio_backend capture-boundary` exercises backend conversion and
buffering before the application callback. It checks muted-input exclusion and
fresh-input preservation at five sample rates with fixed, variable and fragmented
callbacks. A held converter call forces unmute during capture production. Other
cases cover repeated mute, generation wrap, unchanged reply playback, resampling
phase, capture-only conversion and the blocking duplex worker. The file-backed
owner evaluator can use `SNAG_VOICE_EVAL_BACKEND=1` to initialize a custom 24 kHz
backend through miniaudio without opening hardware. Its ordinary file pacing and
input-mute behavior remain unchanged; synthetic rates do not describe a physical
device's negotiated format.

The resident `mute-capture` and `off-capture` CLI cases use that custom backend
with synthetic silence. An evaluator-only 30 ms consumer delay keeps the 20 ms
producer ahead. Both controls fail their three-second wait with the old drain
loop. The corrected owner handles each control between capture batches and
forwards no capture after acknowledgement. The tests verify the slow-reader
interval and require zero recognition or voice-model calls. They qualify control
handling under this backlog, not the original native first-turn hang or physical
capture behavior.

The `playback-capture` case enables that delay only after reply playback starts.
The old drain strands the synthesis producer after 1,920 frames of a 44,160-frame
reply. The corrected owner services synthesis and playback between input batches
and delivers the complete expected PCM without a gap or pause in the selected
file-backed Mac control. The case checks both the delayed-reader intervals and
exact rendered output; successful process exit alone does not pass. This covers
resident output scheduling, not native-provider recognition or physical hearing.

The `exit-capture` case requests application exit during established capture
and requires one final public stop record. The old resident owner exits cleanly
but omits that record because it never marks readiness as announced. Lifecycle
controls also check for a single public stop record. Capture-failure cases retain
their existing reason assertion and can exit as soon as the worker ends, covering
shutdown before normal completion publication.

`tests/test_audio_backend alsa-capture` injects ALSA read and poll results through
the real backend functions and application notification handler, using eventfd
descriptors without opening audio hardware. Fatal read, overrun and wait errors
must report capture loss and make queued input unavailable. Short reads,
temporary unavailable/interrupted reads, explicit stop and playback underrun
recovery are separate controls. A stop following a temporary result must return
zero frames. Builds without ALSA report a skip for this group.

This covers synthetic sample flow. Physical devices, nonlinear loudspeaker echo,
clock drift, human speech intelligibility and live ASR require separate evidence.

## Native terminal transfers

The stock-Mosh argument regression uses an isolated recording SSH stub to verify
the hostname and literal remote command, including --resume, --help, whitespace,
Unicode and shell syntax. It covers leading Mosh option values, attached values,
absolute launcher paths and explicit separators. The loopback Mosh transfer test
omits the manual separator and verifies uploads, downloads and prompt reuse.

The development-source native wrapper is exercised on Linux x86-64 by
`tests/test_remote_terminal.py`: isolated client startup, literal argv, PTY size,
exit/signals and terminal restoration, binary upload and binary/empty download,
collision destinations and actual-path receipts, nested native endpoint ownership,
local GNU screen containing a wrapper, remote GNU screen attach/detach, pending
outbox delivery on wrapped resume, unwrapped resume, and changed-source retention.
The command-name regression checks `/receive` and `/send PATH` help/usage, rejects
the former command names and malformed prefixes; transfer cases use the new names.
A synthetic native peer advertises 64 KiB blocks and verifies every upload DATA
block remains at most 1 KiB, plus complete bytes and digest/EXIT. The nested-screen
binary upload covers the upstream input queue hidden by an intermediate relay.
The detached-screen regression checks receipt scrollback and restoration of a
partly edited draft and its cursor on reattachment. Changed-source checks also
cover same-size edits with restored mtime, requiring the saved SHA256.

On 2026-09-30 a local macOS PTY fixture ran the unmodified Mosh 1.4.0 client
and server with `mosh --local --no-init` inside the native wrapper. It sent one
128-byte file each way, checked the landed bytes and digest/EXIT receipt, kept
protocol text out of captured terminal output, accepted another prompt and
restored the transfer terminal before the wrapper exited on SIGTERM. Mosh
may split a visible long path with cursor-position
sequences; the assertion checks the actual file and final receipt instead of a
contiguous raw PTY path. A separate disposable screen-state relay checks short
title bounds, dropped and duplicate frames, stale replay, cancellation and
resize with exact bytes, prompt reuse and no exposed protocol text.

On 2026-10-01 the full Mac ARM64 wrapper transferred a 1,024-byte file each way
through stock Mosh 1.4.0 to a Linux VM. Both `--no-init --predict=never` and
`--no-init` with default prediction passed content/digest receipts, hidden title
frames, prompt reuse and terminal-mode restoration. Isolated state and a runner
that reaps its own descendants kept the probe separate from existing sessions.
These small-file checks do not qualify bulk throughput or desktop GUI behavior.
The Linux remote-terminal suite passed all 39 cases, including prompt return
when an exited transport leaves a background descendant holding its PTY. Linux
upload/download suites passed with three/five optional skips respectively.

The macOS lean build (`WITH_AV=0 WITH_PDF=0 WITH_OFFICE=0`) ran 39
remote-terminal cases: 36 passed and three platform cases skipped, including
passing handshake replay during transfer and after END. Upload-client and
download-client suites ran 12 and 16 cases respectively, with five and six
existing optional skips and the remaining cases passing.
The complete `make check` stopped at `tests/test_tools`' direct-argv test:
the existing converter sandbox requests a 2 GiB `RLIMIT_DATA` value that this
host rejects, causing helper exit 125. An untouched-baseline build reproduced
the same assertion; this transfer change leaves that sandbox policy unchanged.
The linked macOS libcurl also lacks WebSocket support; the voice-socket test
checks the unsupported response and skips its socket cases by capability.
Fixtures use `TMPDIR=/private/tmp` so symlinked macOS temporary ancestors do
not conflict with the store's real-directory safety checks. The full integration
gate is not recorded as passing on this host.

`tests/test_download_client.py` covers server framing, wrong digests/cancellation,
uncertain model-transfer retention, durable queue IDs/list/remove/clear and
read-only guards. `tests/test_upload_client.py` and the download suite also exercise
pinned trzsz-go revision `665084211187` for explicit transfers. Go clients do not
answer the native availability probe; model exports stay pending until a native
attachment, or can be fetched explicitly and removed from the queue.

`tests/test_remote_ssh.py` uses an isolated loopback OpenSSH daemon, temporary keys
and pinned host verification. It exercises first-hop SSH, remote UTF-8 GNU screen
and two nested SSH hops. This root-only fixture skips when its prerequisites are
absent. All three routes assert bytes, actual workstation-path receipts and
confirmed outbox removal.

Actual macOS terminal UI, desktop file pickers/drag-and-drop, external-network SSH,
arbitrary nested multiplexers and tmux transfer relay remain unqualified. Native
selection is a one-file terminal path prompt. The transfer endpoints and wrapper
are POSIX-only; Windows terminal transfers are outside this implementation.

## Download-page kernel baselines

The download page's Linux baselines are conservative libc/architecture floors,
not experimentally established oldest-working kernels for every executable.
Linux 6.12 was a test environment, not a minimum requirement.

| Target | Conservative baseline | Basis |
|---|---|---|
| x86-64, i686, ARMv6/ARMv7, PowerPC32 | 2.6.39 | musl's fully POSIX-conformant kernel floor |
| AArch64 | 3.7 | upstream ARM64 architecture ABI |
| PowerPC64 little-endian | 3.13 | upstream little-endian/ELFv2 ABI |
| RISC-V64 | 4.15 | stable upstream RISC-V userspace ABI |
| i686 legacy | 2.4.27 | oldest qualified LinuxThreads build kernel; not a libc-wide guarantee |

Sources: [musl platforms](https://wiki.musl-libc.org/supported-platforms),
[Linux 3.7 ARM64](https://github.com/torvalds/linux/blob/v3.7/arch/arm64/Kconfig),
[Linux 3.13 PowerPC](https://github.com/torvalds/linux/blob/v3.13/arch/powerpc/platforms/Kconfig.cputype),
and the [RISC-V port developer's ABI announcement](https://www.sifive.com/blog/all-aboard-part-8-the-risc-v-linux-port-is-upstream).

Earlier x86-64 builds also run on Debian Sarge's Linux 2.6.8 and CentOS 3.9's
backported 2.4.21-50.EL kernel. The latter depends on that vendor's threading
support and does not establish arbitrary upstream Linux 2.4 compatibility.
Those results and their exact scope remain in the manual and records below.
No new oldest-kernel runtime qualification was performed for 0.99.5.

## Release qualification

[RELEASE.md](RELEASE.md) defines publication requirements: every implemented
`PROD_TARGETS` executable ships from one clean tag with matching companions.
Each target needs its own runtime coverage. Experimental builds ship with
explicit limitations and outstanding checks.

For 0.99.1, Linux x86-64, AArch64 and i686 use static musl/application libraries.
Earlier Linux checks include native execution and local QEMU. The 0.99.1 i686
build remains unqualified on Linux 2.4. macOS Intel, ARM64 and universal are
cross-builds targeting macOS 11; actual macOS execution is still untested. ARM64 is ad-hoc signed, Intel unsigned; neither is Developer ID signed
or notarized. Earlier Windows checks ran in PE build 26100 (x64) and 28000
(ARM64). Full desktop and older Windows coverage is pending. ARM64 requires the
OS UCRT. See [DEPENDENCIES.md](DEPENDENCIES.md) for the precise earlier scope.

After 0.99.1, `linux-i686-legacy` adds a separate static non-PIE build with
uClibc-ng/LinuxThreads, compiler TLS emulation, embedded locale data and modern
TLS/CA roots. Its development binary ran on Debian Sarge's Linux 2.4.27-3-386
under QEMU Pentium III: base/IRC units, internal RO and denied-write enforcement,
parallel commands, PTY, interactive resume/exit, TLS distrust/explicit trust/
wrong-hostname rejection and a hostname-based local provider connection.
Coverage is limited to those local fixtures and that kernel. Paid-provider
testing and other 2.4 kernel versions remain outstanding.
Working procfs and replenished secure OS entropy are required; legacy descriptor
flags are non-atomic. This target currently requires a source build.

The existing `linux-x86_64` target also runs on CentOS 3.9's backported
Linux **2.4.21-50.EL** kernel after enabling the shared clock fallback.
Its 3,790,320-byte development executable passed base/IRC, production RO,
parallel commands, PTY, resume, TLS trust/name and hostname-connection checks
in QEMU. That scope applies to the tested CentOS kernel; upstream 2.4 AMD64
coverage remains unverified. The target list is unchanged.

The experimental `netbsd-amd64-legacy` target uses NetBSD 5.2.3's native
libc.so.12/libpthread.so.0 ABI, static application libraries and Unicode,
compiler-rt thread-local emulation, TLS and embedded CA roots. Its 4,172,296-byte
candidate `a3383b75` passed base/configuration/SSE/IRC, read-only tools and denied
writes, parallel commands, PTY exit status, CLI/interactive resume and TLS
trust/hostname checks on an installed NetBSD 5.2.3 guest. Its native two-segment
ELF has a non-executable stack and stack protection, without PIE or RELRO.
NetBSD 10.1's libpthread.so.1 cannot load this artifact. Earlier NetBSD releases
require separate qualification.

The `netbsd-amd64` target uses NetBSD 10.1's native libc.so.12/libpthread.so.1
ABI with PIE, full RELRO, stack protection and a non-executable stack. Candidate
`e5b7a8d8` is 4,268,152 bytes with matching debug symbols. Its static Unicode
engine handles case folding in the C locale. Base/configuration/SSE/IRC,
read-only enforcement, parallel commands, PTY exit status, CLI/interactive
resume and TLS trust/hostname checks passed on the installed 10.1 guest.

Each release's notes distinguish checks of its exact binaries from earlier
implementation evidence. Record local fake-provider checks and paid-provider
runs separately. Do not describe an unperformed platform or live-model
run as passing, and do not turn the historical four-platform bundle defaults
into the production matrix: `PROD_TARGETS` is its source of truth.

External evidence still required for stronger platform claims includes actual
macOS execution and broader Windows desktop/legacy coverage. These disclosed
gaps do not prevent shipping explicitly experimental builds under RELEASE.md.

For 0.99.6, `PROD_TARGETS` is seventeen entries and three targets are explicitly deferred inside the tagged
tree — `linux-i686-legacy`, `linux-riscv64` and `linux-ppc32` — each with its reason recorded in the Makefile
and restated in the release table, the release notes and the download page. Build evidence for this release is
artifact-level: every shipped executable was verified by size, update marker and embedded version, which is
build evidence and not runtime testing, and no new operating-system or kernel runtime qualification was
performed. Linux x86-64 carries the release's one live-provider result — the prompt-cache reuse measurement,
87.5% of input tokens served from cache against 30.0% before the change in a single session — which is
live-provider evidence for that host and provider only. The i686 target is now linked static non-PIE after the
pinned FFmpeg's CELT object refused a static-PIE link; the RISC-V target's FFmpeg wall was fixed before the
target was deferred at the wall behind it; and the 32-bit big-endian PowerPC target fails at a link its pinned
toolchain resolves through the 32-bit powerpc CRT/spec, which introduces a reference to
`__stack_chk_fail_local` (the package's own object carries no such undefined reference) that musl does not
provide. A remedy shape is identified for that last one — supplying the alias, which keeps stack protection;
rebuilding without stack protection also links but drops it — and the fix is carried into the development
build, where the next item to check is boost's `No best alternative for libs/mpi/build/boost_mpi` line.
Prior platform evidence above retains its original scope. By operator decision
on September 23, 2026, PPC32 is an unsupported opt-in recipe outside the 0.99.8
production matrix; its earlier emulated checks do not imply shipment.

## Documentation and current-source coverage

[Render both manuals](CONTRIBUTING.md#preview-the-documentation) from the
same revision. Check the [practice session](DOCUMENTATION.md#practice-without-a-provider)
in a private directory. Compare the ID before exit, in the listing and after
resume. Record the version, platform and actual interfaces tried with the result.
Keep this evidence separate from live-provider and release checks.

September 9 source follow-ups have focused local HTTP/PTY/tmux and component
coverage for active command admission, manual compaction, transcript/queue
rendering and history totals. Those commits postdate the immutable 0.99.4
release. Keep exact source/build identity with test evidence and use each
release's companion manual when inspecting that release.

A feature or behavior fix updates its affected documentation in the same change
under AGENTS.md and EDITORIAL.md. Retain prior platform evidence with its original
scope; neither compilation nor documentation publication establishes a new live
provider or operating-system pass.

## Evidence bundle layout

`make evidencebundle` writes `$(EVIDENCE_DIR)` (default
`build/release-evidence/current-host`) and intentionally skips the external
provider unless a release operator uses `make releaseevidence`. The bundle
contains `release_evidence.json`, `source_audit.json`,
`dependency_closure.json`, and, when built with the fixture,
`terminal_evidence.json`. Record references inside `release_evidence.json` must be
canonical relative paths confined to that evidence directory; absolute paths,
`..`, `./`, duplicate separators, backslashes, and symlink escapes are rejected
by the checker. `make releaseevidence` additionally requires
`OPENAI_API_KEY` and writes `live_provider_evidence.json`;
`tools/check_release_evidence.py --require-terminal --require-live` is the
checker for a complete single-platform evidence record. The optional historical bundle
aggregation command is `make evidencematrixcheck`, with `RELEASE_PLATFORMS` defaulting
to `linux-x86_64 linux-aarch64 macos-x86_64 macos-arm64` and
`RELEASE_EVIDENCE_DIRS` pointing at the copied per-platform bundle directories.
