<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent 0.99.11 — December 29, 2026

The new SSH, VNC and SPICE clients run inside snajpagent. Linux and macOS
also include a native WireGuard client and server.

## Remote machines

On Linux, macOS and BSD, add trusted machines to `remotes.json` in the active dotdir.
Keep the file private (mode `600`) and restart the session owner. See
[Configured machines](https://agent.snajpa.net/manual.html#Configured_machines)
for a complete example.

- **SSH.** Pin the verified server key in the dotdir’s `known_hosts`.
  Share one login across commands, SFTP copies, VNC and named services.
  For an interactive session, run `snajpagent remote --ssh NAME`.
- **WireGuard.** Store private profiles under `wireguard/` in the dotdir.
  Each IPv4 tunnel needs permission to create an interface and add routes.
  It stays up after the session exits. Use `down` to remove it.
- **VNC.** View and control a desktop over SSH by default. Use a direct
  connection only on a protected network.

## VM consoles

Connect to several [SPICE consoles](https://agent.snajpa.net/manual.html#SPICE_VM_console)
through private Unix sockets. Watch for screen changes, send keyboard and
pointer input or boot from a read-only ISO using USB redirection.
POSIX builds with directory-relative file access can also share a folder.
Shares start read-only. The VM needs a WebDAV channel and guest service.

Screen images go to the model provider. Tool arguments, including keystrokes,
enter session history. Keep secrets off screen and out of tool calls.

## Workspaces and voice

- Resume a POSIX Vim workspace at live output. Running agents reattach and
  stopped agents resume once per session. Open `:help` in a split and press
  `q` to return to the draft.
- See queued voice requests before the transcript arrives. Native voice can
  answer follow-up questions while a command is still running.
- Upgrading from 0.99.9? Use `:qa` to save and detach or `:wqa!` to save
  and stop all workspace agents. Since 0.99.10, `:qa!` skips the final save
  and detaches.

Experimental [Android](https://github.com/snajpa/snajpagent/tree/0.99.11/android)
and [iOS](https://github.com/snajpa/snajpagent/tree/0.99.11/ios) builds are
available from source.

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

See the [changelog](https://github.com/snajpa/snajpagent/blob/0.99.11/CHANGELOG.md)
for the full change list, the [manual](https://agent.snajpa.net/manual.html)
for command details and the [qualification ledger](https://github.com/snajpa/snajpagent/releases/download/0.99.11/QUALIFICATION.md)
for runtime coverage and limitations.
