<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent 0.99.13 — December 31, 2026

[SPICE](https://agent.snajpa.net/manual.html#SPICE_VM_console) accepts
`127.0.0.1:PORT` as well as a Unix socket. Use a private socket on shared
hosts. Anyone who can reach the TCP port can see and control the guest.

For [ISO images and shared folders](https://agent.snajpa.net/manual.html#SPICE_installation_media_and_shared_folders),
use an absolute path on the machine running snajpagent, such as `C:/VM/install.iso`.

See [machine setup](https://agent.snajpa.net/machines.html) for SSH keys,
VNC access and IPMI controller permissions.

## Install or update

Choose your OS, architecture and ABI on the [downloads page](https://agent.snajpa.net/downloads.html).
Verify the file against `SHA256SUMS` before installing. The page labels
experimental builds and links to installation instructions. The macOS
executables lack Developer ID signatures and notarization.

Stable builds check for updates automatically by default. Launch the new
executable to use it. For a running session, stop the owner and resume
the saved session. Reattaching keeps the original process running.

[Changelog](https://github.com/snajpa/snajpagent/blob/0.99.13/CHANGELOG.md) ·
[Manual](https://agent.snajpa.net/manual.html) ·
[Platform tests and limits](https://github.com/snajpa/snajpagent/releases/download/0.99.13/QUALIFICATION.md)
