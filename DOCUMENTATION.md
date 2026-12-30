<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Learn snajpagent

[Install](README.md#install-and-choose-a-provider) · [Practice](#practice-without-a-provider) ·
[Choose a task](#choose-a-task) · [Get back to work](#recover-a-session) ·
[Read the manuals](#read-the-manuals)

## Where do I type?

Look at the screen before pressing Enter. The same key can select a session,
send a private request to the model, or post a message to everyone in a room.

| If you see | Try this | How to leave |
| --- | --- | --- |
| Your shell prompt | `snajpagent -l` lists sessions on this host. | Start or resume a session. |
| Rollout | `/status` shows the model. `/session` identifies the agent. | `/s d` detaches on supported terminals. `/exit` stops the session. |
| IRC chat | `/names` shows the room. Plain text goes to chat. | `/rollout` returns to local work. `/chat` comes back. |
| A workspace picker | Move with `j` and `k`. `o` reads history. Enter takes you into a session. | `:sessions` reopens the picker. |
| NORMAL in a live pane | `:help` opens workspace help. Press `q` to return, `i` to type. | `:qa` saves and detaches on POSIX. `:wqa` saves and stops the agents. |
| INSERT | Type `/help` for session commands. | Esc returns to NORMAL. |
| A page of output | In less, use Space, `b` and `/word` to read or search. | `q` closes less. In a workspace, `:reports` finds earlier output. |

A **session** holds one agent and its history. Its running process is the
**owner**. A **workspace** arranges views of sessions. A split can show a
second view of the same agent. Check the session IDs to tell them apart.

## Practice without a provider

Use a POSIX shell and a copy of `snajpagent` on PATH. This exercise keeps its
state under a new directory in your home. The empty configuration skips setup;
`-m none` discards prompts to the model. Keep this shell open.

```sh
lab=$(mktemp -d "$HOME/snag.XXXXXXXX") &&
(umask 077; : > "$lab/config.ini") &&
snajpagent --dotdir "$lab" -m none -N practice
```

1. At the session prompt, type `/session` and press Enter. Note the ID.
2. Type `/help`. Find the file commands. Close the pager if it opens.
3. Type `/exit`. You should see a resume command and get your shell back.
4. List the saved session and resume it:

   ```sh
   snajpagent --dotdir "$lab" -l
   snajpagent --dotdir "$lab" -m none --resume -N practice
   ```

5. Compare `/session` with the ID from step 1. Type `/exit`. The session
   stays under `$lab`. Omit `--dotdir` and `-m none` for your normal account.

Next, [ask a question about a project](README.md#work-on-a-project).
A real turn sends information to your provider and may incur charges.
Use `/ro` for an inspection first. Regular turns can run commands and change
files with your permissions.

## Try the bundled commands

With a release binary, run these commands from a POSIX terminal:

```sh
snajpagent busybox --list
snajpagent busybox sh -c 'printf "one\ntwo\n" | grep two'
```

The second command prints `two` using the same shell and utilities as a new
agent session with default settings. If the list includes `rg`, try
`snajpagent rg --files` in a project directory. It lists files using ripgrep's
ignore rules. See [shell selection](examples/README.md#choose-a-command-shell)
to run commands with your host's utilities.

## Choose a task

Try a row when you need it. The last column gives a heading to search for in
`man snajpagent`. In less type `/` and the heading, then Enter. To find the
literal command `/queue`, search for `//queue`.

| Task | First exercise | Manual heading |
| --- | --- | --- |
| [Start a session](README.md#first-launch) | Name it with `-N build`. Check `/session`. | First session |
| [Steer a turn](README.md#control-a-turn) | While busy, Enter steers. Use `/queue TEXT` for later and `/queue` to review. | Queue |
| [Keep a task active](README.md#keep-working-toward-a-goal) | Give `/goal` a stopping condition. Inspect `/goal` for blockers. | Goals |
| [See what ran](README.md#control-a-turn) | Use `/verbose 1` for tool activity, `/r` for running jobs, `/history 5` for recent turns. | Pinned PTY jobs |
| [Arrange agents](README.md#vim-workspaces) | Compare `:vsplit` with `:new tests`. Use Ctrl-W then `w` to switch panes. | Switch and split windows |
| [Open a browser](README.md#browser-terminal) | Run `:web on`. Open the private link. End sharing with `:web off`. | Browser terminal |
| [Share a file](README.md#files-and-voice) | Stage `/attach PATH`, inspect `/attachments`, remove it with `/detach NUMBER`. | Transfer and attach files |
| [Talk to a session](README.md#files-and-voice) | Check `/voice`. Use `/dictate` for an editable draft. | Voice conversations |
| [Coordinate a team](README.md#work-together) | On loopback, verify nicks with `/names` before mentioning an agent in chat. | Native IRC |
| [Change settings](examples/README.md) | Compare `/model list` with `/status`. Try a setting before saving it. | Configuration |
| [Extend a project](examples/README.md#skills) | Inspect `/skills list` for workflows and `/mcp list` for external tools. | Project roles and skills |
| [Use another host](examples/README.md#remote-machines) | Check the build, verify the host and inspect its endpoint settings. | Configured machines |
| [Check a server](examples/README.md#ipmi-controllers) | On Linux or macOS, use a private controller profile to read power status. | IPMI controllers |
| [Automate a task](README.md#use-it-in-scripts) | Use `-e` and check its exit status. Watch running sessions with `snajpagent top`. | Scripting |

On a small screen, follow [Android](android/README.md#start-the-app) or
[iPhone](ios/README.md#start-a-conversation) first. On a tablet, try
[Android split view](android/README.md#work-on-a-tablet) or [the iPad sidebar](ios/README.md#work-on-ipad).

## Recover a session

In a shell on the same host, use `snajpagent -l` with the original account
and state directory. Match the ID even if the name looks familiar.

- **Detached:** `snajpagent --attach ID` reconnects to a live owner on Linux
  and macOS. **Attached:** release the original terminal with `/s d` first.
- **Stored:** `snajpagent --resume ID` starts the owner again. Active goals
  and armed queued work can run immediately. Check `/goal` and `/queue` before
  stopping if you want to leave work paused.
- **Missing pane:** `snajpagent vm -l` lists layouts. `snajpagent vm --resume NAME`
  restores the layout and can restart several agents. Use `--no-web` for a terminal.
- **No reply:** check `/status` for model `none`, `/r` for running tools and
  `/queue` for paused prompts. Check external changes before retrying work.
- **Missing command after an upgrade:** reattaching leaves the old owner in
  memory. Exit normally and resume with the new executable.

For more symptoms search **Troubleshooting** in the manual. Back up stopped
sessions before using **Convert stored sessions** or **Optimize stored sessions**.

## Read the manuals

- Run `snajpagent -V`. Use the manual shipped with that build. `-h` prints
  shell syntax. `--help` opens the manual when available.
- The [published reference](https://agent.snajpa.net/manual.html) follows the
  last site publication. For this checkout, [preview all ten guides and the
  searchable reference](CONTRIBUTING.md#preview-the-documentation) locally.
- [Release notes](RELEASE-NOTES.md) describe upgrading to the tagged version.
  [Unreleased changes](CHANGELOG.md#unreleased) and [implementation status](IMPLEMENTATION_STATUS.md)
  cover later source. [Qualification](QUALIFICATION.md) records tested platforms.
- To modify snajpagent, start with [building and testing](CONTRIBUTING.md),
  then [trace a request through the design](design/README.md).
