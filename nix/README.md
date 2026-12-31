<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Native Nix development

Use the checked-in development environment on Linux x86_64/ARM64 or macOS
ARM64. It tracks the NixOS 26.11 stable release branch. Install Nix with the
`nix-command` and `flakes` experimental features
enabled, then enter the shell from this checkout:

Check the [dependency profile](#dependency-profile) before comparing a local
build with a download. For a pin change, run the [Nix checks](#checks-and-updates).
For standalone builds, use the [target inventory](../DEPENDENCIES.md).

```sh
nix develop
./configure --debug --require-av --require-pdf --require-audio-device
make -j2
make check
```

Classic `nix-shell` loads the same environment and lock without requiring the
flake CLI. For a one-shot command, use `nix develop --command COMMAND` or
`nix-shell --pure --run 'COMMAND'`. Shell entry only prepares dependencies;
`./configure` explicitly updates the checkout's tracked `config.mk`.
Keep those local configuration changes out of unrelated commits.
The development toolchain disables fortify to support unoptimized debug and
test builds; release recipes retain their existing hardening flags.
On channel-free installations, classic `nix-shell` may report a failed global
nixpkgs lookup before using the locked Bash supplied by this environment.

Current `nixos-26.11` no longer supports Intel macOS. Its development shell
is therefore unavailable. The existing portable Intel Mac release cross-build
keeps its separate pinned toolchain.

## Dependency profile

The shell includes the native C/C++ toolchain, GNU make, pkg-config, CMake,
Ninja, Rust/Cargo, Python, Git, tmux, ps, less and manual formatters. It supplies
Jansson, libyaml, zlib, Zstandard, curl, FFmpeg, Poppler, PNG, archive/XML
libraries and the patched `snajpagent-vterm` terminal library. The native
desktop clients use the same Mbed TLS crypto and PNG libraries. The shell
provides libssh with SFTP and sets `WIREGUARD_ARCHIVE` to the pinned source.
`./configure --minimal` disables both, even in this shell.

Both Windows targets link the SSH, IPMI, VNC and SPICE clients. The IPMI
build adapts a private extraction of the pinned library for WinSock and
console input. Python runs only at build time. The Windows workers use
native paths and pipes. They need no installed client programs.

`TOOLBOX_LIBS` selects the bundled BusyBox shell and utilities. The applets
include ripgrep, linked with the resident voice code in one Rust archive.
`./configure --minimal` keeps these commands in the Nix shell. Use
`make TOOLBOX_LIBS=` for a host-shell build instead. Run
`snajpagent busybox --list` to inspect the image. See
[toolbox builds](../design/toolbox.md) for cross-target differences.

Audio development uses the repository's patched miniaudio, libdatachannel,
SpeexDSP and Whisper inputs, plus Opus and the ICE/DTLS/SRTP libraries.
Miniaudio stays pinned to 0.11.23, the version targeted by these patches,
independently of the development nixpkgs update.
Resident voice links the pinned Rust speech library. ALSA and PulseAudio
libraries are available on Linux. Model files, credentials and physical
devices remain runtime inputs; entering the shell downloads no speech models
and opens no devices.

Linux includes LibreOffice for the command-based Office importer. On macOS,
install LibreOffice separately if Office conversion is needed. The shell does
not bundle a linked LibreOfficeKit runtime. Configure reports the available
Office backend.

To rebuild edited Rust speech sources, use `make native-speech`, then pass
`TOOLBOX_LIBS= RESIDENT_SPEECH_LIB="$PWD/build/native-speech/release/libsnajpagent_speech.a"`
to make for a voice-only Rust archive and the host shell. To rebuild with both
voice and ripgrep, re-enter the Nix shell after editing their sources.

## Checks and updates

`nix flake check` builds the native application with required media, PDF,
terminal and audio dependencies, then runs the focused lifecycle and skills
checks. It fails if configure would disable a required feature.
`nix develop --command python3 tests/test_nix_development.py` also checks both
shell entrypoints and evaluates all three supported platform/architecture pairs.

`flake.lock` pins the exact development `nixos-26.11` revision and content
hash. To update it manually:

```sh
nix flake update nixpkgs
nix flake check --print-build-logs
```

The **Update development nixpkgs** GitHub workflow runs on Mondays at 06:17 UTC
and through manual dispatch. It tests the candidate lock on Linux x86_64/ARM64
and macOS ARM64 before creating or updating the
`automation/nixpkgs-stable` pull request. Only the tested lock is committed.
Updates require normal review and merge. The workflow uses `GITHUB_TOKEN`;
repository settings must allow GitHub Actions to create pull requests.
Only its final PR job has contents/PR write permissions.

Release cross-builds keep their existing separate pin in `nix/nixpkgs.nix`.
The scheduled development update leaves that input and the release matrix
unchanged.
