<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent 0.99.12 — December 30, 2026

Every release binary now includes BusyBox. Linux and macOS also include IPMI
tools for checking servers independently of their operating systems.

## Check the command shell when upgrading

Agent commands now run under BusyBox sh by default. The shell prefers its
bundled utilities over programs of the same name on `PATH`. Run
`snajpagent busybox --list` to see what’s included on your platform, including
`rg` where available. To use one host utility, give its full path. To keep
your host shell for new sessions, set `shell` under `[tool]` to its absolute
path. See [shell selection](https://agent.snajpa.net/settings.html#shell).

## Configure a machine

- Keep your existing `remotes.json` or move named endpoints and their services
  to `config.ini` or private `config.d/*.ini` files. Define each name once.
  Required connections open before work begins. A session can save its own
  names and restore connections on resume. See [remote machines](https://agent.snajpa.net/machines.html).
- Add a private [IPMI profile](https://agent.snajpa.net/machines.html#ipmi)
  and check `snajpagent ipmi rack1 power status`. Power and boot changes are
  off by default. Enabling them also permits the agent to make those changes.
  Serial-over-LAN has a separate switch for the operator’s console.
- Set a [certificate and key](https://agent.snajpa.net/manual.html#HTTPS_and_IRC_certificates)
  for browser HTTPS. Use `ircs://` for encrypted IRC with server verification.
  Anyone who can reach the IRC listener can join. Keep it on a trusted network.

## Control a session

During a turn, **Enter** steers the agent. Press **Tab** at the end of a draft
or use `/queue` to save a follow-up. A new `/ro` query stays in the draft
until it can start a separate turn or you queue it explicitly. Try the
[practice session](https://agent.snajpa.net/sessions.html) and follow the
[guides](https://agent.snajpa.net/guides.html) through workspaces, transfers
and recovery.

The experimental [Android](https://github.com/snajpa/snajpagent/tree/0.99.12/android)
and [iOS](https://github.com/snajpa/snajpagent/tree/0.99.12/ios) source builds
keep Esc and Ctrl in reach and add a session sidebar on wide screens.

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

See the [changelog](https://github.com/snajpa/snajpagent/blob/0.99.12/CHANGELOG.md)
for the full change list, the [manual](https://agent.snajpa.net/manual.html)
for command details and the [qualification ledger](https://github.com/snajpa/snajpagent/releases/download/0.99.12/QUALIFICATION.md)
for runtime coverage and limitations.
