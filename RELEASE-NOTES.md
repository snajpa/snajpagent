<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent 0.99.10 — December 26, 2026

Open a session or Vim workspace in a local browser, use the browser’s
microphone and speakers for voice, and check which service tier handled your
last reply. If you use Vim workspaces, update your quit commands before upgrading.

## Upgrade: Vim quit and shutdown commands have changed

**Replace `:qa!` with `:wqa!` to save and stop all workspace agents.** In
0.99.9, `:qa!` stopped the agents under the workspace’s control. In 0.99.10,
`:qa!` detaches and skips the final write; running agents keep working.
Use `:qa` to save and detach on either version. If you used `:wq` or `:x`
as save-and-detach shortcuts, use `:qa` now. In 0.99.10, those commands stop
the focused agent.

| In 0.99.10 | What it does |
| --- | --- |
| `:q` / `:qa` | Close the focused pane / save and detach the workspace. Closing the last pane with `:q` saves and detaches. |
| `:q!` / `:qa!` | Close or detach without the final write. Earlier autosaves remain available. |
| `:w` / `:wa` | Save the focused session’s buffers and drafts / save the layout and all drafts. |
| `:wq` / `:wqa` | Save and stop the focused agent / save, stop the workspace’s agents and exit. |
| `:x` / `:xa` | Like `:wq` / `:wqa`, writing only changed state. |

Shutdown waits for a successful save. Attach any live sessions you want `:wqa`
to stop. A busy agent blocks an ordinary shutdown; use `:wq!` or `:wqa!` to
interrupt active work after saving. `ZZ` runs `:x`; `ZQ` runs `:q!`. `:close`
keeps the last pane open, and `:only` closes the other panes while their
agents keep running. Use `:detach` to release one session without leaving
the workspace.

On the experimental Windows workspace, the single agent runs inside the
workspace process. Stop it with `:session quit` before detaching, or use
`:wqa` to save and stop it before exiting.

## Open a session or workspace in the browser

On POSIX builds with Vim support, run `snajpagent -w` for a single session or
`snajpagent vm -w --resume NAME` for a saved workspace. From an open terminal
workspace, `:web on [PORT]` shares the current panes, `:web link` shows the
link again, and `:web off` stops sharing. Keep the link private: it grants
terminal control.

Closing the tab leaves the terminal running. To restart the server, keep the
tab open, press Ctrl-C in the launching terminal, then run the printed resume
command. The tab reconnects on the saved port. Use `-w 0` to choose a free port
or `--no-web` to return to the terminal. Press F2 in place of Ctrl-W when the
browser reserves that shortcut. Drag to copy in the browser or a terminal Vim
workspace.

## Use voice in Vim or the browser

With audio support and a compatible provider, run `/voice on` in a Vim pane
or browser session. In the browser, choose **Enable microphone** or press F8,
then grant access. The active tab supplies the microphone and speakers;
reloading, closing or replacing the tab stops its audio. Start voice again
after reconnecting. In Vim, voice stays with the session where you started it.
`/voice mute` keeps the microphone reserved; `/voice off` releases it while
assigned coding work continues.

Native voice restores available conversation on startup and waits for fresh
speech or new working-model output before speaking. Work requests go directly
to the working model, and reply audio can play even if the input transcript
arrives late. Capture failures stop voice with a diagnostic. When launched
with `--debug`, voice can retain raw microphone and rendered playback audio
locally in the session directory; use that flag only where recording is appropriate.

**Experimental resident voice** is available in the portable Linux x86-64
and macOS Intel, Apple Silicon and universal builds. It requires separate
model assets. Recognition and synthesis run locally by default; recognized
text and conversation context still use the configured Responses provider.
Optional provider transcription sends lossless audio to the configured
transcription service.

## Choose a service tier and recover provider work

- Use `/fast ultra` to request Ultrafast without changing models. `/model list`
  marks models that advertise support. `/fast on` still requests priority;
  `/fast off` selects standard service. When you select a model that advertises
  tiers without Ultrafast, requests use the provider default until you return
  to a supported model.
- After a reply, `/status` compares the requested and reported tiers and shows
  time to first output and total response time. A generic `default` report
  leaves routing unconfirmed. Availability and charges depend on the provider.
- With automatic retry enabled, overload and credit-limit failures can wait and
  retry on the current provider. Set `[agent] max_turn_retries_overloaded` or
  `max_turn_retries_overlimit` to bound each case; both default to `0` (unlimited).
  A policy stop holds the affected goal across resume; other goals can continue.
  Use `/goal` to see the blocker.
- Context-capacity failures stay on the selected model while snajpagent fits
  the request or recovers from saved history. Proactive compaction leaves room
  for new work between summaries.
- A turn starts with the names of configured MCP servers. The model loads one
  server’s permitted tool definitions when it needs them. Servers that require
  initialization can set `protocol_version`; registered public OAuth clients
  can set `public_client = true` in their server configuration.
- A provider named `lmstudio` can discover loaded context windows and reasoning
  options. The context budget defaults to the loaded instance’s window.

## Manage sessions and local teams

- From rollout, ask the agent to start local peers, check their replies and
  arrange them in an open POSIX Vim workspace. Each peer can have its own IRC
  nick and provider charges. Check `/names` before assigning room work. IRC has
  no authentication or TLS; use loopback, a trusted network or a secure tunnel.
- Keep typing or interrupt the agent while it lists goals in a long session.
  After resume, `list_goals` reconstructs missing history once and reuses it
  for later pages.
- On resume, an initial chat message goes to the current hosted IRC room before
  a saved goal continues.
- Attached panes open at the latest output. Switching workspaces preserves
  drafts and reattaches eligible panes. Use `:recover` after reopening to review
  chat drafts that had no recipient.
- On Windows, native session creation saves the session under its final ID
  before the first provider turn, fixing a startup failure.
- For a text-first source build, use `./configure --minimal`.

## Install or update

Choose the download for your OS, architecture and ABI and verify it against
`SHA256SUMS` before installing. The release matrix covers 18 targets across
Linux, macOS, Windows, FreeBSD, NetBSD and OpenBSD. Experimental builds retain
their labels and runtime limits. macOS executables are unsigned by Developer
ID and unnotarized; see the manual for the per-file quarantine exception for
a verified download. Office rendering requires a compatible LibreOffice installation.

Stable binaries use `latest` and enable automatic updates by default.
Commit-suffixed development binaries use `latest-dev` and default to updates
off. An update takes effect at the next launch. To switch a running owner to
the new executable, stop it deliberately and then resume the saved session;
any active goals can continue on resume. Back up session data before offline
conversion or optimization.

See the [changelog](https://github.com/snajpa/snajpagent/blob/0.99.10/CHANGELOG.md)
for the full change list, the [manual](https://agent.snajpa.net/manual.html)
for command details and the [qualification ledger](https://github.com/snajpa/snajpagent/blob/0.99.10/QUALIFICATION.md)
for runtime coverage and limitations.
