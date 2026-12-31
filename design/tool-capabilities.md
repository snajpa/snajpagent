# Unconditional model tool capabilities

Use the first section for the catalog contract. For dispatch, choose
[local owners](#local-session-and-workspace-control), [machines](#configured-machines),
[consoles](#spice-console), [IRC](#irc-lifecycle), [timers](#timer),
[file delivery](#workstation-file-delivery) or [pinned commands](#pinned-commands).
Check the [I/O rules](io-rules.md) before changing an authorization decision.

## 0.99.7 contract

Every ordinary provider request receives the complete native tool catalog. Goal
status, read-only mode, queue state, network configuration, continuation mode,
and session-leader role do not remove schemas. The catalog is a capability
contract, not an authorization grant: native dispatch returns a durable factual
`not_run`/terminal result when the current runtime cannot or must not perform a
call.

The catalog includes exploration, file modification, command/process, media,
web-search, goal lifecycle, timer, and IRC tools. Provider-native web search
keeps its provider-specific type while remaining present in every projection.
Configured audio routes and live IRC endpoints affect execution only.

Read-only turns keep their existing no-side-effect policy. Their full catalog is
still visible; side-effecting calls receive the existing read-only refusal. The
same rule applies to missing credentials, unavailable audio routes, absent IRC
runtime, invalid process handles, and configured tool rules.

## Configured machines

The owner reads `config.ini` and private `config.d/*.ini` fragments in
bytewise order. `[endpoint NAME]` and `[service NAME/SERVICE]` supply the
inventory alongside legacy `remotes.json` entries. Duplicate names fail.
`[remote]` switches gate schemas, admission and startup. `ssh` covers
SSH-backed desktops, while `vnc` covers both VNC transports. `spice` applies
to the independent console client. Shell and file access remain separate.

`endpoints` lists configured sources and session names. A name
references a configured source directly. The source selects credentials;
on POSIX each name can have its own SSH master. Windows runs each command,
SFTP copy or VNC request in a separate connection. Required shared connections
stop startup on Windows. Read-only turns allow list and show.
Session edits publish a new overlay without rewriting operator settings.
The owner resolves startup names before applying that overlay, then opens
required connections before optional session connections. A removed source
cannot fall through to a different machine with the same session name.

`ssh_exec`, `scp` and `wireguard` share ordinary command admission, handles,
output paging, cancellation and replay. WireGuard profile changes discard
both streams before journaling to protect key material. `ssh_tunnel` owns one
libssh session per endpoint. `route` adds or removes configured listeners.
The same executable runs the SSH and WireGuard workers. A private control
socket carries requests for the shared SSH connection. The owner checks
pins in the active dotdir before authenticating. `scp` uses SFTP. Startup
connections and provider and MCP routes use the same state. Private Unix
sockets carry HTTP with the original URL and TLS identity. `vnc` speaks RFB
directly or through an SSH channel on the current connection. It confirms
input with a framebuffer update and returns screens through the image asset path.
All SSH connections use the same host trust and public key policy. The
terminal wrapper `snajpagent remote --ssh NAME` opens a separate login
with a PTY. Explicit wrapper commands retain their own transport policy.

## Local session and workspace control

POSIX builds with Vim support offer `sessions` and `vim_workspace` outside
independent goal scope. Read-only turns retain the schemas and refuse calls.
Both tools use the current dotdir. Session launch shares Vim's bootstrap;
live messages use independent submission with sender attribution. Public
output reads the existing history projection through a read-only snapshot,
filtered to response chunks and turn completions. The shared tool renderer
shows action and short target ID at level 1, then the normal argument and
result previews at level 2 and retained detail at level 3.

## SPICE console

The default build exposes `spice` outside independent goal scope. Read-only dispatch
refuses every action. The model supplies a name and a private Unix socket or
literal `127.0.0.1:PORT` to `connect`, which returns a full frame. TCP is for
trusted single-user hosts; it has no ticket or filesystem access control. `list` returns the owner's open clients.
The session owner polls the native SPICE channels without blocking. It
validates actions, decodes the software primary and retains images. No
interpreter or host viewer handles the display. Each client has its own input channel,
image baseline, pending changes and sample clock. `disconnect` releases the
named client. Owner exit closes all clients. Replay uses retained images only.

`watch` accepts a single client name or `*` for all clients. The latter favors
the least recently sampled eligible client, applies the interval per client
and shares the frame and byte limits across the batch. Each image names its
client. Input always needs one exact name. Missing or lost targets never fall
back to a different console.

Linked clients merge invalidations into a pending rectangle. Workers flag a
changed display and return its pixels when sampled. At a sampling boundary the
client compares its pixels with the last delivered RGB frame, ignores unchanged
repaints, and sends the bounding crop plus the requested margin. A replacement
primary starts a full frame. `watch` returns up to eight frames in one tool
result, following the video sampling budget and shared media byte limit.
Changes between samples can cancel each other. Only requested observations
create PNG assets. Input flush confirms transport, so the model checks the
guest's response with `watch` or `screen`.

Each named client owns its ISO and folder. `insert` redirects one emulated
USB CD from a regular image. USB auto-connect stays off. `eject` and a
guest-initiated removal release the CD. `share` opens WebDAV only after
selecting an explicit folder, overriding the library's public-directory
default. `unshare` clears the backing directory and resets read-only mode.
`list` distinguishes channel availability and guest port state from the
requested share. Verify file access in the guest. Disconnect releases the
media; replay never reopens host paths. Raw USB disks belong to the VM's
hardware configuration.

## Timer

`timer` is an ordinary always-visible tool. Positive `delay_ms` and nonblank
`text` create an independent timer; `id` replaces one armed timer. `action=list`
returns IDs and deadlines. `action=cancel` or `delay_ms=0` cancels a named timer,
requiring omitted or null text. Without an ID, cancellation requires a sole armed
timer; no timers is a successful no-op. `recurring=true` repeats at `delay_ms`
intervals; false, null or omission selects a one-shot.

Schedules survive restart. A due receipt atomically consumes the one-shot or
rearms the recurring timer and admits its text as host-originated input. The next
recurring deadline is in the future; missed intervals coalesce into one wakeup.
Recovery retains an accepted pending input rather than firing the timer again.
Timer turns follow ordinary policy fences and leave paused or blocked goals
unchanged unless an explicit valid lifecycle action resumes one.

## IRC lifecycle

`irc_connect`, `irc_host`, and `irc_disconnect` expose the existing engine-owned
endpoint transitions. `irc_send`, `irc_state`, and `irc_topic` remain available
in the same catalog. Endpoint/privilege/connection checks happen at dispatch;
there is no schema gate based on whether the process started networked. A
successful dynamic connect/host enables the existing runtime tick and future
room-context projection. `irc_sleep` holds model delivery with timeout, accepted-nick
mention and message-count wakeups. `irc_compact` configures asynchronous IRC-only
context summaries through a branch of the same model and context. Both controls
persist; the operator transcript remains complete. See [IRC attention](irc-chat.md#model-controlled-attention-and-irc-context-summaries).

## Audit

`tests/test_context.c` checks that every projection variant has the same complete
function-name set, with only the provider-native search type varying by provider.
The check covers no goal, active/paused/blocked/completed goal state, read-only,
queued state, and network-disabled configuration. Existing runtime refusal tests
remain responsible for proving that visibility does not bypass read-only or
other execution constraints.

## Workstation file delivery

`send_file` is always advertised and requires `path`. Dispatch first commits a
pending export in the existing remote session, then probes for a live native
workstation client. A queued result reports intent, not delivery; acknowledged
completion requires digest confirmation and EXIT. The configured tool wait
bounds foreground admission; expiry or an admitted `/yield` returns pending
intent while one transfer worker retains the wire. `download_queue list` exposes
the stable pending ID until acknowledgement. Synchronous native receipts enter
the model result; background receipts appear in ordinary UI after restoration. Source bytes
stay outside tool output. Read-only rejects export creation.

`download_queue` is always advertised with list/remove/clear actions and stable
item IDs. Listing is allowed in read-only mode; mutations follow its ordinary
refusal. Removal cancels matching active transfer work and intent while preserving
source and completed local files.
Detached, unwrapped, interrupted and changed-source exports remain pending.
Explicit `/receive` and `/send` retain trzsz-go interoperability.
See [remote-terminal.md](remote-terminal.md) and the manual's Model tools and
Terminal file transfers sections for the wire and recovery lifecycle.

## Pinned commands

`running_commands` explicitly owns a full-PTY child for the session rather than
for one pending tool call. Actions start/list/show/write/stop use the existing
managed-process pump, redaction, input queue and cancellation machinery. Ordinary
exec/write_stdin handles remain separate and must settle normally. Read-only
turns admit list/show only. Each request receives derived job states without
captured output, keeping compaction aware of the existing children.

Definitions (stable ID, name, initial command, shell, directory, explicit resume
command, enabled flag) use required journal event kind274/version1 and optional
checkpoint payload version5. A newly resumed owner executes enabled hooks once;
live attachment and compaction do not. Stop commits disabled flags before signals.
Failures preserve definitions and report start_failed. Output stays in private
session files, inspected as bounded redacted base64 tails rather than repeated
conversation output. Natural exits never trigger implicit restarts.
