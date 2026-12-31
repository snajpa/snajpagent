<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Configure a session

[Learn the controls](../DOCUMENTATION.md) · [Provider settings](#provider-settings) ·
[Terminal](#workstation-terminal) · [Machines](#remote-machines) ·
[Skills](#skills) · [MCP](#mcp-servers) · [Tool rules](#tool-rules)

## Try a setting in isolation

Use a fresh state directory to try an example. In a POSIX shell at the
repository root, create a private main file and run the local controls:

```sh
lab=$(mktemp -d "$HOME/snag.XXXXXXXX") &&
install -m 600 examples/terminal.ini "$lab/config.ini" &&
snajpagent --dotdir "$lab" -m none -N settings
```

Check `/session`, then `/exit`. Keep `--dotdir "$lab"` on each subsequent
command in this exercise. `-m none` disables model requests. A separate state
directory still uses your OS account and permissions.

For normal use, back up `~/.snajpagent/config.ini` privately. Merge settings
into existing sections. You can also put complete
sections in `config.d/*.ini` beside the main file. Keep directories mode 700,
files 600. The main file loads first, followed by visible fragments in filename
order. Define each section in one file only. `/config` edits the main file.
Edit fragments directly and run `/configure` in each running owner. If a reload
fails, fix the reported file and retry. The old settings stay in effect.

## Provider settings

First launch offers interactive setup. For an existing environment credential,
choose a model your account can use and replace `MODEL` in this example:

```ini
[agent]
provider = openai
model = MODEL
retry_auto = true

[provider openai]
base_url = https://api.openai.com
api_key = ${OPENAI_API_KEY}
```

Set `OPENAI_API_KEY` in the launching environment. A literal key in a prompt
or shell command can enter history. Use `snajpagent login status` to see the
source of credentials, then `/status` to check the session selection. Saved
selections refer to the provider by its local name. To replace a managed token,
repeat login. See [account choices](../README.md#supported-providers).

On Windows the program looks under `HOME`, falling back to `USERPROFILE`.
`--dotdir DIR` selects the state directory explicitly. Use Windows file
permissions and command syntax. The INI keys stay the same.

## Workstation terminal

[terminal.ini](terminal.ini) chooses where downloads land and how explicit
Vim copies reach the clipboard. Set `download_dir` on the **workstation** that
runs `snajpagent remote`. Check the path in the transfer receipt. A remote
session's `/attach` reads a file on the **host**. `/receive` brings workstation
files into the unsent draft. `/attachments` shows them before submission.

## Remote machines

Existing `remotes.json` entries still load. To use INI instead, move each
host and its services together. Duplicate names stop startup.

Review [endpoints.ini](endpoints.ini). Replace the host and user. Remove services
you do not need. Keep startup connections optional until you know they work.
Pin the independently verified SSH host key in `known_hosts` in the active
state directory. Check the permissions of any identity file.

On Windows, use a development build with SSH and IPMI. Give `identity` an
absolute path such as `C:/Users/me/.ssh/desk_ed25519`. Limit access to your
account. Each command, copy or VNC request connects separately. Leave out
startup connections, routes and WireGuard profiles.

The sample disables VNC, SPICE and WireGuard and leaves startup connections
commented out. To check the syntax with the practice directory above:

```sh
mkdir -m 700 "$lab/config.d" &&
install -m 600 examples/endpoints.ini "$lab/config.d/20-desk.ini" &&
snajpagent --dotdir "$lab" -l
```

Expect the saved `settings` session. Listing checks configuration; it leaves
host connectivity untested. In a configured session, ask `/ro List endpoints
and show desk.` Confirm the intended account before asking the agent to connect.
A session alias keeps its source's settings. Ask to reset an unused alias to
remove it. See **Remote permissions** in the [manual](../snajpagent.1) before
making a connection required. An unavailable required service stops startup.

### IPMI controllers

Check for `ipmi` in `snajpagent -h`. Set the controller address and account in
[ipmi.ini](ipmi.ini). Save it as a private `config.d/30-ipmi.ini` (mode 600 on POSIX).
Set the named environment variable before launch or give the absolute path
to a private password file.
Run `snajpagent ipmi rack1 power status` to check the connection. Leave
`control` and `sol` off for monitoring. See **IPMI controllers** in the
[manual](../snajpagent.1) before enabling either.

## Skills

A skill supplies reusable instructions. Read the [authoring example](skills/skill-authoring/SKILL.md),
then check its metadata without installing it:

```sh
snajpagent skills --dotdir "$lab" validate "$PWD/examples/skills/skill-authoring"
```

Inspect `snajpagent skills paths` for discovery roots. In a session use
`/skills refresh`, `/skills show ID` and `/skills use ID -- REQUEST` with
a trusted package. `/skills` shows active guidance. `/skills clear ID` unloads it.
See [discovery order and lifetime](../design/skills.md).

## MCP servers

[mcp.ini](mcp.ini) describes an external tool server. Replace the sample URLs,
identity, scope and client registration with the server's own values. Keep
secret files private. Check the server's actual tool names before declaring
read-only tools. Ordinary turns can use supported tools outside that list
unless denied. Review the data each tool sends.

After reload, inspect `/mcp list` and `/mcp status docs`. Follow the private
login command if required. `/mcp tools docs` shows the permitted declarations.
After a server update, `/mcp reload docs` stages a refresh at a turn boundary.
See [catalog and authentication behavior](../design/mcp.md).

## Tool rules

Choose **one** example. Matching proceeds in order and the first matching
rule decides. Combining the examples unchanged can hide later rules.

| Example | What to check |
| --- | --- |
| [Audit](io-rules/audit.ini) | The unconditional allow records the call and permits it. |
| [Deny selected text](io-rules/deny-dangerous.ini) | Patterns match specific text. Other commands remain possible. |
| [Allowlist](io-rules/allowlist.ini) | Only `exec_command` passes. Even file reads and collecting a running handle use separate tools. |

The shell can perform many operations under one tool name. Use OS access
controls for isolation. To test policy matching with local fixtures, see
[the rule semantics](../design/io-rules.md) and `make rulescheck` in the
[build guide](../CONTRIBUTING.md#choose-a-test).

## Choose a command shell

The default BusyBox shell in release builds prefers bundled commands.
Use `/usr/bin/grep` for a single host command on a machine with that path.
To use the host shell's command lookup throughout a new session, set its
absolute path in `config.ini`:

```ini
[tool]
shell=/bin/sh
```

Remove the setting to return to the build default. A session that already
selected its own shell with `set_command_shell` retains that choice on resume.
