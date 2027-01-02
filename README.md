<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent

Run a coding agent on the machine with your files. Start with one prompt.
Leave a long job running, follow it from a browser or arrange several
agents in a Vim workspace.

[Download](https://agent.snajpa.net/downloads.html) ·
[Learn the controls](DOCUMENTATION.md) ·
[Manual](https://agent.snajpa.net/manual.html) ·
[Build](#build-from-source) · [Release notes](RELEASE-NOTES.md)

## Install and choose a provider

Choose the [download](https://agent.snajpa.net/downloads.html) for your OS,
CPU and ABI. In a user-owned directory, rename it `snajpagent` (`snajpagent.exe`
on Windows). **Compare the checksum with the download row or `SHA256SUMS`
before you run the file.** For archives, verify the archive before extraction.

| System | Check SHA-256 | Choose a build |
| --- | --- | --- |
| <a id="install-on-linux"></a>Install on Linux | `sha256sum ./snajpagent` | Match CPU and minimum kernel. |
| <a id="install-on-macos"></a>Install on macOS | `shasum -a 256 ./snajpagent` | Apple Silicon, Intel or universal (macOS 11 or later). |
| <a id="install-on-windows"></a>Install on Windows | `Get-FileHash .\snajpagent.exe -Algorithm SHA256` | Experimental x64 or ARM64. Use PowerShell. |
| <a id="install-on-freebsd"></a>Install on FreeBSD | `sha256 -q ./snajpagent` | Use legacy amd64 on 5.1/5.5. |
| <a id="install-on-openbsd"></a>Install on OpenBSD | `sha256 -q ./snajpagent` | Match amd64 to 7.9, 5.9 or 3.5. |
| <a id="install-on-netbsd"></a>Install on NetBSD | `cksum -a SHA256 ./snajpagent` | amd64 for 10.1 or legacy pthread ABI for 2.0/5.2.3. |

With Command Prompt use `certutil -hashfile .\snajpagent.exe SHA256`.
On systems without SHA-256, including NetBSD 2.0, verify on a trusted newer
machine and transfer over a trusted channel.

On Unix run `chmod +x ./snajpagent` and `./snajpagent -V`. On Windows run
`.\snajpagent.exe -V`. Add the program's directory to PATH or use the full
path in place of `snajpagent` below.

**macOS:** the experimental binaries lack Developer ID signing and notarization.
If macOS blocks a verified file you trust, clear quarantine for that file only
with `xattr -d com.apple.quarantine ./snajpagent`. Keep system protections on.

For mobile builds see [Android app and CLI](android/README.md) or
[iPhone and iPad](ios/README.md). Both apps are experimental.

### First launch

Tools run with your OS permissions. They can read files, change them and
run commands without asking first. Use a separate account for isolation.

In your shell, name your first session:

```sh
snajpagent -N build
```

If setup opens, choose a [provider](#supported-providers), sign in and pick a
model. Provider requests can cost money. To try the controls without signing
in, [start a practice session](DOCUMENTATION.md#practice-without-a-provider).

## Work on a project

A **session** holds one agent, its working directory and its history.
The local conversation is called **rollout**. At the prompt, type `/status`
to check the model, then `/session` to find the session ID. If a pager opens,
close it to return (`q` in less).

New sessions start in your home directory. Replace `~/src/parser` with a
project you can share with your provider. Start with one read-only question:

```text
/ro In ~/src/parser, where are the tests for empty input?
```

Check the answer against the files. To make a change, enter `/verbose 1` to
see tool activity, then send an ordinary prompt:

```text
In ~/src/parser, add a test for empty input. Run the test and show the result.
```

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

Use `snajpagent -l` in a shell on the same host to see live sessions and the
ten most recent stored sessions. `-l 0` shows only live ones.

| What you want | At the prompt | Later, in the shell |
| --- | --- | --- |
| Keep working in the background | `/s d` | `snajpagent --attach -N build` |
| Stop now and return later | `/exit` | `snajpagent --resume -N build` |
| Watch without taking control | Leave the session open | `snajpagent top` |

On Linux and macOS, one interactive terminal controls each live session.
Detaching stops local audio and active transfers. Use the ID instead of `-N build`
if names repeat. Check `/queue` and pause goals before exit if you want to
keep work from continuing on resume. Reopen the last session with
`snajpagent --resume --last`.

**Stuck?** [Find out which view has the keyboard](DOCUMENTATION.md#where-do-i-type)
or [recover a session](DOCUMENTATION.md#recover-a-session).

## Vim workspaces

A **workspace** saves a layout. A **pane** shows a session or another view.
With Vim support, run `snajpagent vm -N review`. Select a session. Press `i`
to type or `Esc` for NORMAL mode. Enter colon commands in NORMAL mode.

1. `:vsplit` shows a second view of the same session.
2. In the new pane, `:new tests` creates a second agent. To bring in an existing
   one, use `:session ID`. Release the old terminal first with `/s d`.
3. Press `Ctrl-W` then `h` or `l` to move left or right. Use `:help` to
   see more keys, `q` to return, `:reports` to read command output.
4. Use `:qa` to save and detach on POSIX. Use `:wqa` to save and stop all
   workspace agents. Run `snajpagent vm --resume review` to return.

Linux and macOS reattach running agents **and restart stopped agents** on
workspace resume. Saved drafts stay unsent. The experimental Windows workspace
supports one live agent; use `:session` to start it again.

**Upgrading from 0.99.9?** Replace `:qa!` with `:wqa!` to save and stop busy
agents. Since 0.99.10, `:qa!` skips the final save and detaches.

### Browser terminal

On POSIX with Vim support, run `snajpagent -w` for a new session or
`snajpagent vm -w --resume review` for the workspace. Open the printed link
and leave the command running. **Keep the link private. It grants terminal
control.** Use `F2` instead of `Ctrl-W` if your browser reserves the key.
In NORMAL mode, use `:set fontsize` to choose the text size or `:set fontsize=11`
to fit more panes. In a standalone browser session, press `Ctrl-Shift-Space`.

To listen on a specific interface, pass `-w IPV4:PORT`.
For HTTPS, set `certificate` and `private_key` under `[tls]` before launch.
Use `:web on` to share an open workspace, `:web off` to stop sharing and
`--no-web` at launch to return to the terminal. See [browser controls](https://agent.snajpa.net/manual.html#Browser_terminal).

## Files and voice

- `/attach PATH` stages a host file for the next prompt. Review `/attachments`
  and remove an unsent item with `/detach NUMBER`. Use `/s d` to detach a session.
- `/dictate` records a draft. Enter finishes recording, Escape cancels it.
  Review the draft before sending it.
- `/voice on` starts a conversation. In a browser, choose **Enable microphone**.
  `/voice mute` reserves the microphone. `/voice off` releases it and leaves
  coding work running.

Recordings and images can leave the host. Check [audio settings](https://agent.snajpa.net/manual.html#audio)
and provider charges before starting.

## Work together

**Anyone who can reach the IRC listener can join and direct work.** Use
loopback or a trusted network. Use `ircs://host` for encryption and server
verification. Bare addresses use plain IRC. Each agent runs tools locally.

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

## Administer a configured machine

Define a [named endpoint](examples/README.md#remote-machines) in `config.ini`
or `config.d/*.ini` for SSH commands, SFTP copies or a VNC desktop.
Pin the verified SSH host key in `known_hosts` in the active state directory.
Existing `remotes.json` entries still load. By default, sessions restore
saved names and connections on resume.

On POSIX, run `snajpagent remote --ssh desk` to open a terminal on
an endpoint named `desk`. Use `/receive` to upload or `/send PATH` to download.
See [terminal transfers](https://agent.snajpa.net/manual.html#Terminal_file_transfers)
for Mosh, tmux and pending files.

VNC and SPICE can send screen images to the provider. WireGuard on Linux and
macOS needs permission to create an interface and add routes.

The built-in IPMI tools connect directly to a server’s
management controller. Set up a [private IPMI profile](examples/ipmi.ini), then try
`snajpagent ipmi rack1 power status`. Power changes and Serial-over-LAN
require separate opt-ins. See *IPMI controllers* in snajpagent(1).

## Project settings and tools

- Put local instructions in `AGENTS.md`. Pass `-d DIR` for each additional
  documentation root. Use `/skills list` to find reusable workflows.
- Inspect `/mcp list` and `/mcp tools SERVER` for external tools. See
  [configuration examples](examples/README.md) for skills, MCP and tool rules.
- Use `/config` to edit settings or `/configure` to reload external changes.
- Release builds use BusyBox sh for agent commands. Run `snajpagent busybox --list`
  to see which utilities take precedence over `PATH`, including `rg` where
  available. Use an absolute path for one host utility or [choose a host shell](examples/README.md#choose-a-command-shell).

## Use it in scripts

```sh
snajpagent -e -- 'Run the tests in ~/src/parser and summarize failures'
```

Read the answer on stdout. Diagnostics and the resume hint go to stderr.
Check the exit status and the test results separately. To send work to a
running agent, use `snajpagent send SESSION_ID -- 'Check the pending changes'`.
Check the receipt before resending.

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

### Credentials and configuration

`snajpagent login status` reports credential sources without contacting a
provider. For an Enterprise Admin Console token with Codex permission:

```sh
printf '%s\n' "$CODEX_ACCESS_TOKEN" | snajpagent -m codex/MODEL login codex --with-access-token
```

Replace `MODEL` with an available ID. Existing defaults stay unchanged. For
manual setup see [provider configuration](examples/README.md#provider-settings).

### Paths and updates

Keep the executable in a user-owned directory such as `$HOME/.local/bin`.
Stable binaries update in the background and show a restart banner.
Set `auto_update = false` under `[agent]` to opt out. Development debug
binaries default to updates off and follow `latest-dev` when enabled.
Ordinary source builds have no updater. Exit and resume to load new code.

## Build from source

```sh
git clone https://github.com/snajpa/snajpagent.git
cd snajpagent
./configure
make
```

Check the detected features before installing. See [building and testing](CONTRIBUTING.md)
for system dependencies, the minimal build, Nix and platform targets.

## Reference

Read `man snajpagent` or run `snajpagent --help`. Use `snajpagent -V` to match
the program to its [manual source](snajpagent.1). The [web manual](https://agent.snajpa.net/manual.html)
reflects the last site publication.

[Documentation map](DOCUMENTATION.md) · [Design](design/README.md) ·
[Changes](CHANGELOG.md) · [License: GPL-2.0-only](COPYING)
