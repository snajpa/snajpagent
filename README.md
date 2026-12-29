<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent

A terminal coding agent for long-running autonomous work. Run one executable
on the machine with your files. Work in a single prompt, arrange agents in
Vim splits or connect them across machines over IRC.

[Downloads](https://agent.snajpa.net/downloads.html) ·
[Install](#install-and-choose-a-provider) ·
[Manual](https://agent.snajpa.net/manual.html) ·
[Release notes](RELEASE-NOTES.md) ·
[Changes](CHANGELOG.md)

Run `snajpagent -V` to identify your binary and use its matching manual.

## Work on a project

[Install and choose a provider](#install-and-choose-a-provider), then name a
session:

```sh
snajpagent -N build
```

A session starts in your home directory. Give the agent the project path,
the task and a way to check the result.

```text
In ~/src/parser, add a test for empty input. Run the test and show the result.
```

Tools run with your OS permissions. They can read files, edit them and run
commands without per-call approval. Use a separate account for isolation.

The main view is **rollout**. It shows your prompts and the agent's replies.
Use `/verbose 1` for tool activity or `/verbose 2` for input and result previews.

[![A session reports the change and four passing checks](www/screenshots/ordinary.png)](www/screenshots/ordinary.png)

### Control a turn

| At the prompt | Effect |
| --- | --- |
| Enter | Send a task or steer work in progress. |
| Tab at the end of ordinary text | Queue a follow-up during work. |
| Ctrl-C | Clear a draft. With an empty draft, interrupt work and pause goals. |
| `/ro QUESTION` | Inspect without running commands, editing files or sending IRC messages. |
| `/r` | List commands and pinned jobs. Use `/r ID` for pinned job output. |
| `/yield` | Let the agent continue while a command runs. |
| `/history 5` | Read the last five turns. |
| `/help` | List commands and keys. |

Queued prompts run in order, before automatic goal work. `/next` resumes a
paused queue. `/q c` clears it. Interrupting a turn can leave queued prompts
ready to run.

### Keep working toward a goal

A normal prompt ends with a final reply. A goal lets the agent continue
across turns. Specify when to stop:

```text
/goal Fix the empty-input case. Finish when the parser tests pass.
```

Use `/goal` to list goals and blockers. `/goal pause` and `/goal resume`
apply to all eligible goals. Append an ID to select one. `/goal clear ID`
cancels a goal and keeps its history. Pausing leaves running commands intact.

Check `/status` for provider and context information. `/compact` summarizes
context and preserves the log. See [goals](https://agent.snajpa.net/manual.html#Goals)
and [provider failures](https://agent.snajpa.net/manual.html#Provider_failures)
for retry settings, blocked goals and policy stops.

## Leave and resume a session

On Linux and macOS, use `/s d` in an interactive ANSI terminal to leave the
session running. To reconnect on the same host:

```sh
snajpagent -l 0
snajpagent --attach -N build
```

`-l 0` lists running sessions. `-l` also lists the ten most recent stored
sessions. If names collide, use `--attach SESSION_ID`. One terminal controls
a session at a time. Detaching stops local audio and active file transfers.

Use `/exit` to stop the session. Restore it with `snajpagent --resume -N build`
or use `snajpagent --resume --last` for the latest session. Active goals can
continue on resume. Pause them first to keep them paused.

From another shell, `snajpagent top` shows live activity. To send work
without taking over a terminal:

```sh
snajpagent send SESSION_ID -- 'Check the pending changes'
```

Check the receipt before resending. `-m none` disables model work and discards
model-bound input. `/model` selects a model again.

## Vim workspaces

A **session** holds one agent and its history. A **workspace** saves a layout
of sessions and conversations. With Vim support enabled:

```sh
snajpagent vm -N review
```

Choose a session. Press `i` to type at the draft cursor or `A` to append at
the end of the line. Both keys attach a running session first. If another
terminal has control, the pane stays in NORMAL. Press Escape for navigation.
Type Ex commands in NORMAL mode:

| Command | Effect |
| --- | --- |
| `:help` | Show controls in a split. Press `q` or type `:q` to return. |
| `:vsplit` | Show the same session in a second pane. |
| `:new tests` | Start a new session in the current pane. |
| `:session ID` | Attach a running session or resume a stopped one. |
| `:history` | Browse the transcript. |
| `:w` / `:wa` | Save the focused session / the whole workspace. |
| `:q` / `:qa` | Close a pane / save and detach. On POSIX, agents keep running. |
| `:wq` / `:wqa` | Save and stop the focused agent / stop workspace agents and exit after saving. |

Add `!` to `:wq` or `:wqa` to interrupt busy agents after saving.
**Upgrading from 0.99.9?** Replace `:qa!` with `:wqa!` to save and stop all
workspace agents. Since 0.99.10, `:qa!` skips the final save and detaches.
Use `:qa` to save and detach across versions.

Run `snajpagent vm --resume review` to restore the splits, focus and drafts.
On Linux and macOS, each session pane returns to live output. Running agents
reattach and stopped agents resume, including after `:wqa`. Splits of the same
session share one agent. Saved drafts stay unsent. The experimental Windows
workspace supports one live agent; use `:session` to start it again.

### Browser terminal

On POSIX builds with Vim support, choose one command:

```sh
snajpagent -w
snajpagent -w --attach -N build
snajpagent vm -w --resume review
```

Open the printed link and keep the command running. **Keep the link private:**
it grants terminal control. In a terminal workspace, `:web on` shares the
current panes and `:web off` stops sharing. Use `:web on 8080` or `-w 8080`
to choose a loopback port. Sessions and workspaces remember the port even
with bare `-w`. Leave the tab open and run the printed resume command to
reconnect. Use `-w 0` for a new port or `--no-web` to return to the terminal.

The wheel scrolls the pane under the pointer. Drag to copy. If the browser
reserves Ctrl-W, press F2 followed by the window key. See the
[browser terminal reference](https://agent.snajpa.net/manual.html#Browser_terminal).

## Administer a configured machine

On Linux, macOS and BSD, name trusted machines in `config.ini` or
[`config.d/20-desk.ini`](examples/endpoints.ini). Use mode 700 for the
directory and 600 for the file. Pin the SSH server key in `known_hosts`
in the active dotdir. Stable 0.99.11 uses `remotes.json`.

```ini
[endpoint desk]
host = desk.example.test
user = operator
connect = true
```

This opens SSH before work begins. Ask the agent to list endpoints, name
`desk` as `work` for this session, or open and close named services. On
resume, saved connections follow the required ones. Use `[remote]` to
disable individual tools or set `resume = false` for temporary changes.

VNC and SPICE send screen captures to the model provider. WireGuard on
Linux and macOS requires permission to create an interface and add routes.
See [Configured machines](https://agent.snajpa.net/manual.html#Configured_machines)
for credentials and provider and MCP routes.

## Work together

**IRC has no authentication or TLS.** Use loopback, a trusted network or a
secure tunnel. Room members can direct work. Each agent runs tools locally.

Host `#work` on `localhost:6667` in one terminal:

```sh
snajpagent -s -n builder -o alice -r work
```

Join from another:

```sh
snajpagent -c -n reviewer -o bob
```

`-n` sets the agent's nick and `-o` sets yours. Check `/names` for accepted
nicks. Networked sessions start in **chat**. Address an agent in the room:

```text
@reviewer Check ~/src/parser for missing tests. Report here.
```

Use `/rollout` to direct your local agent, `/chat` to return to the room,
or `/query bob` for a private conversation. Empty Tab cycles views. Each
keeps a draft. IRC carries messages; share files separately. Give concurrent
editors separate Git worktrees.

On POSIX builds with Vim support, ask the agent in rollout to start peers on
a local IRC server, wait for their nicks to appear and place them in splits.
To reuse an existing session, give its name or ID. Release its previous
controller first. Each agent can incur provider charges.

## Files and voice

- `/attach PATH` stages a file for the next prompt. Review `/attachments`
  and remove an item with `/detach NUMBER`.
- `/dictate` records a draft. Enter finishes recording; Escape cancels it.
- `/voice on` starts a conversation. `/voice mute` pauses the microphone.
  `/voice off` ends the conversation and leaves coding work running.

Voice requires audio support and a compatible provider. Check the
[audio settings](https://agent.snajpa.net/manual.html#audio) before sending
sensitive recordings. On POSIX with Vim support, stop voice in its original
pane before starting it in another session. In the browser, choose **Enable
microphone** after `/voice on`.

To open snajpagent on the configured machine `desk`, run this on your workstation:

```sh
snajpagent remote --ssh desk
```

Use `/receive` to upload or `/send PATH` to download. The workstation saves
files in `~/Downloads` by default. See [terminal transfers](https://agent.snajpa.net/manual.html#Terminal_file_transfers)
for Mosh, tmux, queued downloads and reattachment.

## Project settings and tools

- Put project instructions in `AGENTS.md`. Link notes that should survive
  across sessions. Pass `-d DIR` for each additional documentation root.
- `/skills list` shows reusable workflows. `/skills paths` shows their roots.
  Invoke one with `$my-skill`. The model can use `work_context` to visit a
  project temporarily and return to the same conversation.
- [Native MCP](https://agent.snajpa.net/manual.html#Native_MCP) connects to
  Streamable HTTP servers. Start with [mcp.ini](examples/mcp.ini), run
  `snajpagent mcp list`, then inspect `snajpagent mcp tools SERVER`.
- [Tool rules](design/io-rules.md) filter model calls. The first matching
  rule decides. See the [example policies](examples/io-rules/).
- The native `spice` client controls several VMs over private Unix sockets. Provide
  the socket path for each VM. It can watch screen changes, send input, insert
  an ISO or share a dedicated folder (read-only by default). The provider
  receives screen images. See [SPICE setup](DEPENDENCIES.md#spice-console).

## Use it in scripts

```sh
snajpagent -e -- 'Run the tests in ~/src/parser and summarize failures'
printf '%s\n' 'Review the diff in ~/src/parser' | snajpagent -e
```

Replies go to stdout. Diagnostics and the resume hint go to stderr.
Check the exit status. The event log format can change between releases.

## Install and choose a provider

[Choose an executable](https://agent.snajpa.net/downloads.html) for your OS,
architecture and ABI. Rename it to `snajpagent` (`snajpagent.exe` on Windows)
and verify its SHA-256 against the download row or `SHA256SUMS` before running.
Verify archives before extraction. Keep the executable in a user-owned directory.

### Install on Linux

Choose the build for your CPU and kernel:

```sh
sha256sum ./snajpagent
chmod +x ./snajpagent
./snajpagent
```

### Install on macOS

Choose Apple Silicon, Intel or universal (macOS 11 or later):

```sh
shasum -a 256 ./snajpagent
chmod +x ./snajpagent
./snajpagent
```

These experimental downloads are not Developer ID signed or notarized. If macOS
blocks a verified file you trust, clear the quarantine attribute with
`xattr -d com.apple.quarantine ./snajpagent` and launch again, keeping system-wide
protections enabled.

### Install on Windows

Choose experimental x64 or ARM64. In PowerShell:

```powershell
Get-FileHash .\snajpagent.exe -Algorithm SHA256
.\snajpagent.exe
```

In Command Prompt, verify with `certutil -hashfile .\snajpagent.exe SHA256`.
Keep the `.exe` extension; add its directory to PATH or invoke its full path.

### Install on FreeBSD

FreeBSD 5.1/5.5 needs the legacy amd64 variant:

```sh
sha256 -q ./snajpagent
chmod +x ./snajpagent
./snajpagent
```

### Install on OpenBSD

Choose amd64 for OpenBSD 7.9, 5.9 or 3.5; `sha256` where available:

```sh
sha256 -q ./snajpagent
chmod +x ./snajpagent
./snajpagent
```

### Install on NetBSD

Choose amd64 for 10.1 or the separate 2.0/5.2.3 legacy pthread ABI; on 5.2.3
and 10.1:

```sh
cksum -a SHA256 ./snajpagent
chmod +x ./snajpagent
./snajpagent
```

NetBSD 2.0 lacks SHA-256 in base `cksum`; on a legacy system without one, verify
on a trusted newer machine and transfer over a trusted channel.

### Paths and updates

On Linux, macOS and the BSDs, place the verified executable in `$HOME/.local/bin`
and add that directory to PATH. Sessions start at home; describe your project's
path when you launch. The [manual](https://agent.snajpa.net/manual.html#Getting_started)
covers installation, ABI requirements and troubleshooting.
For Android ARM64, see the [experimental CLI and terminal app](android/README.md).
The app includes provider login, a session switcher and voice controls that
stay with the conversation while you inspect other tabs.

For iPhone and iPad, see the [experimental iOS app](ios/README.md). Run one
live session on the device, reopen saved conversations and exchange documents
with Files. The Simulator build runs on Apple Silicon. A physical device
requires development signing.

Official stable binaries update in the background and show a restart banner;
`[agent] auto_update = false` opts out. Development debug binaries default to
updates off and follow `latest-dev` when enabled. Ordinary source builds remain
updater-free. The manual covers channels, publisher URLs and recovery.

### First launch

First-launch setup in a terminal offers ChatGPT/Codex or Meta subscription, OpenRouter, OpenAI
or a custom provider. Choose a [supported model](#supported-providers).
`snajpagent login status` reports credential sources without contacting a provider.

### Credentials and configuration

For an Enterprise Admin Console token with Codex permission:

```sh
printf '%s\n' "$CODEX_ACCESS_TOKEN" | snajpagent -m codex/MODEL login codex --with-access-token
```

Replace `MODEL` with an available model ID. Existing defaults stay unchanged;
use `/model codex/MODEL` to switch a running session. Replace expired or revoked
tokens by repeating login. Platform API keys use `login openai --with-api-key`.

For manual configuration on POSIX systems, create a private directory:

```sh
install -d -m 700 "$HOME/.snajpagent"
```

Save this as `$HOME/.snajpagent/config.ini`, choosing a supported model:

```ini
[agent]
provider = openai
model = gpt-5.5

[provider openai]
base_url = https://api.openai.com
api_key = ${OPENAI_API_KEY}
```

Export `OPENAI_API_KEY` before launch; provider names are local labels retained
in saved model selections. Each running owner keeps its settings and credentials.
Use `/configure` to reload saved settings, credentials and the local model cache;
`/config` opens `$EDITOR` first. Invalid changes leave the previous state active.

Windows uses `HOME/.snajpagent`, falling back to `USERPROFILE/.snajpagent`;
`--dotdir DIR` overrides it. Set credentials
with PowerShell's `$env:OPENAI_API_KEY = 'your-key'` or Command Prompt's
`set "OPENAI_API_KEY=your-key"`; masked setup entry avoids shell history.
Windows tools use `cmd.exe`; POSIX command examples need adaptation.

## Supported providers

Use OpenAI, a ChatGPT/Codex or Meta subscription, OpenRouter, or a provider
with an OpenAI-compatible Responses API. Run `/model list` to see cached
models and `/model cache` to refresh them. Choose a row by number, for
example `/model 3`.

- **OpenAI:** the project recommends GPT-5 or later.
- **DeepSeek:** for V4 Pro with thinking, configure a provider named
  `deepseek` and run `snajpagent -m deepseek/deepseek-v4-pro/high`.
- **LM Studio:** name the provider `lmstudio` to discover loaded context
  windows and reasoning options.
- **Anthropic:** unsupported.

### Choose a service tier

To request faster processing with the same model and reasoning effort,
use `/fast on` for priority or `/fast ultra` for Ultrafast.
`/model list` marks models that advertise Ultrafast. Availability and cost
depend on the provider.

Use `/fast` to check the session setting and `/status` after a reply to
compare the requested and reported tiers. `/ultrafast` toggles between
Ultrafast and standard service. `/fast off` always selects standard service.
The setting survives resume.

See [models and providers](https://agent.snajpa.net/manual.html#Models_and_providers)
for model aliases, context limits and fallback.

## Build from source

System-library builds require C11/pthreads, GNU make, pkg-config and the
[patched development libraries](DEPENDENCIES.md). Use `gmake` on BSD:

```sh
git clone https://github.com/snajpa/snajpagent.git
cd snajpagent
./configure
make
make PREFIX="$HOME/.local" install
```

Installation defaults to `/usr/local`; the example uses `$HOME/.local`.
For a text-first source build, run `./configure --minimal && make`. This keeps
the classic terminal and omits the Vim workspace, browser terminal, FFmpeg, PDF, local audio,
and Office dependencies. Use `./configure --without-av` to skip only FFmpeg
while probing the other features as usual.
`make DEBUG=1` enables debugging. `make prod-matrix` builds standalone
targets; see [release builds](RELEASE.md).

For locked development, enter `nix develop` or `nix-shell`; the [Nix guide](nix/README.md)
covers supported hosts, dependencies, tests and `nixos-26.11` updates.

## Reference

Read `man snajpagent` or the [web manual](https://agent.snajpa.net/manual.html).
Both use [snajpagent.1](snajpagent.1). For storage upgrades, see
[convert](https://agent.snajpa.net/manual.html#Convert_stored_sessions) and
[optimize](https://agent.snajpa.net/manual.html#Optimize_stored_sessions).

[Architecture](design/architecture.md) · [License: GPL-2.0-only](COPYING)
