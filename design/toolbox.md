<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Bundled command tools

## Entry points and precedence

`snajpagent busybox --list` reports the commands in that image. `snajpagent
busybox NAME ...` passes arguments directly to BusyBox. `snajpagent rg ...`
selects its ripgrep applet where present. Dispatch happens before opening an
agent session, loading credentials or installing the agent's signal handlers.
`snajpagent -- rg ...` still starts a prompt. An applet can change process
state or call `exit`; it never runs inside the session owner.

The default tool shell is BusyBox ash in standalone mode. For ordinary command
names the shell handles its own syntax, functions and builtins, then prefers
applets over PATH. BusyBox can run suitable commands without another exec.
Ripgrep always runs in a fresh process. `env` and `xargs` use BusyBox's applet
lookup too. A command containing a directory component goes to the filesystem.
To use bash, select its actual path. No directory of shims, unpacked executable,
PATH mutation or machine-wide registration is needed. A child doing its own
PATH lookup, a script's shebang and an explicit host shell are separate choices.

The owner resolves its executable before changing directory. On Linux and
Android BusyBox can re-exec `/proc/self/exe`; the Windows port locates its own
module. macOS and BSD re-exec with the absolute path and an explicit `busybox`
argument so that a nested shell can change directory or clear PATH. The tool
passes a command as one argument to `sh -c` through the usual environment,
workdir, redirection and PTY setup. Pinned jobs persist the logical shell, not
an installation path. A host shell selected by configuration or a session event
keeps its original path and syntax. Tool rules and OS permissions still apply;
the toolbox is not a sandbox.

## Building

The portable Nix recipes and the native Nix development environment build a
private archive from the sources pinned in `native/toolbox/sources.json`.
`native/toolbox/busybox.py` uses upstream Kconfig, the generated applet table
and Kbuild object selection. It starts with defconfig on Linux and Android,
the matching upstream MinGW configuration on Windows and the portable utility
groups on macOS and BSD. The build disables installation, setuid handling and
unverified internal HTTPS fallback. Some applets need system facilities or
external programs, for example a usable OpenSSL client for BusyBox wget HTTPS
where enabled. Windows compatibility functions have private symbol names so
they cannot replace agent, regex or thread library functions. The release
metadata includes the effective BusyBox `.config`, license and credits.

`native/toolbox/ripgrep.patch` turns the pinned upstream CLI into a library.
It passes the applet arguments through both of ripgrep's parsing passes and
uses the process allocator. Normal ignore handling, regex matching, formats
and exit codes come from ripgrep. The optional PCRE2 backend is off. Rust code
is linked as one static library, including the resident speech implementation
on the targets that supply it. The locked dependency graph and license notices
travel with the build. Plain make without `TOOLBOX_LIBS` keeps the standalone
host-shell build and fetches no dependencies.

## Target constraints

- Linux uses musl. The 32-bit x86 build uses the i586 Rust target because
  the i686 Rust distribution assumes SSE2 and the agent supports Pentium II.
- Both macOS slices include ripgrep. The universal build combines those slices.
- Android uses the existing API 28 NDK target. The iOS client has no local
  command process backend.
- Windows ARM64 includes ripgrep. Windows x86-64 retains the NT 5.2 import
  floor, below the Windows API required by the Rust standard library.
- NetBSD 10 and OpenBSD 7.9 include ripgrep. OpenBSD needs the pinned Rust
  source component and its matching library lockfile to build `std` offline.
- Both FreeBSD targets and the earlier OpenBSD and NetBSD targets lack APIs
  or compatible layouts required by the current Rust runtime. For example,
  FreeBSD 8.4 lacks `pipe2` and `pthread_getthreadid_np`, and OpenBSD 5.9
  lacks `futex`. On those targets the shell still has BusyBox grep and looks
  up `rg` on PATH. The agent never labels grep as ripgrep.

## Checks

`tests/test_toolbox.py` exercises the image directly with an isolated PATH.
`tests/test_running.py` drives the command tools through a local provider,
including pinned jobs and switching to a host shell. Run `make check` in the
configured Nix environment to exercise both interfaces. Use the actual target
image for CPU-floor tests: `rg --version` alone can succeed on an older CPU
even when a file search would execute an unsupported instruction.

```sh
python3 tests/test_toolbox.py ./snajpagent
# On a host without bundled ripgrep, add --without-rg to the command above.
qemu-i386-static -cpu pentium2 ./result-linux-i686/bin/snajpagent rg -m1 SPDX src/base.c
```

## Executable size

The December 30, 2026 comparison used `eaef881b` and the toolbox changes on
that base. Both sets used the same `nix/portable.nix` targets, production
flags, version string and empty update base. Each size counts the stripped
executable only; debug files and notices remain separate. Applet counts come
from the generated dispatch tables and include `rg` where present. The
universal image has two slices with the same commands.

| Target | Applets | rg | Before (bytes) | With tools (bytes) | Added (MiB) | Growth |
| --- | ---: | :---: | ---: | ---: | ---: | ---: |
| freebsd-amd64 | 162 | no | 29,075,352 | 29,550,128 | 0.45 | 1.6% |
| freebsd-amd64-legacy | 160 | no | 28,829,240 | 29,309,840 | 0.46 | 1.7% |
| linux-aarch64 | 390 | yes | 30,391,528 | 33,933,584 | 3.38 | 11.7% |
| linux-armv6 | 390 | yes | 28,403,624 | 32,419,588 | 3.83 | 14.1% |
| linux-i686 | 390 | yes | 31,942,080 | 35,421,324 | 3.32 | 10.9% |
| linux-ppc64le | 390 | yes | 36,879,680 | 41,011,512 | 3.94 | 11.2% |
| linux-riscv64 | 390 | yes | 29,027,064 | 32,585,552 | 3.39 | 12.3% |
| linux-x86_64 | 390 | yes | 40,016,336 | 43,260,880 | 3.09 | 8.1% |
| macos-arm64 | 163 | yes | 27,052,784 | 29,930,928 | 2.74 | 10.6% |
| macos-universal | 163 | yes | 58,444,528 | 64,124,336 | 5.42 | 9.7% |
| macos-x86_64 | 163 | yes | 31,381,912 | 34,182,388 | 2.67 | 8.9% |
| netbsd-amd64 | 163 | yes | 31,731,032 | 35,309,304 | 3.41 | 11.3% |
| netbsd-amd64-legacy | 160 | no | 28,863,824 | 29,328,120 | 0.44 | 1.6% |
| openbsd-amd64 | 163 | yes | 30,637,176 | 33,882,296 | 3.09 | 10.6% |
| openbsd-amd64-early | 160 | no | 28,687,640 | 29,154,528 | 0.45 | 1.6% |
| openbsd-amd64-legacy | 162 | no | 31,126,088 | 31,625,368 | 0.48 | 1.6% |
| windows-arm64 | 177 | yes | 23,900,672 | 27,118,080 | 3.07 | 13.5% |
| windows-x86_64 | 176 | no | 28,797,952 | 29,492,736 | 0.66 | 2.4% |

The Rust archive uses one code generation unit and full LTO in production.
The search code uses `opt-level = "s"`; speech and its compute kernels keep
level 3. Linux BusyBox uses `-Os` and participates in the final LTO link.
The applet help text uses BusyBox's built-in compression. The executable
needs no unpacker, cache directory or installation step.

On Linux x86-64, a development comparison of three production profiles gave:

| Profile | Executable bytes | Regex search (ms) | Literal search (ms) |
| --- | ---: | ---: | ---: |
| Rust level 3 trial | 44,366,800 | 50.74 | 41.16 |
| Rust level z trial | 42,781,648 | 63.40 | 45.97 |
| Selected build | 43,260,880 | 50.63 | 41.52 |

These are whole-build comparisons; the trials preceded the final applet and
LTO adjustments. Measurements interleaved commands pinned to one CPU with
output discarded. The medians exclude two warmups: 27 runs of `rg -j1 -c`
over `src tests` with `[a-z]snag|snag_[a-z]{3,5}\(` or `SPDX`, and 71 runs
of `-V`. Median `-V` time was 5.19 ms before and 4.92 ms with the tools.
These measurements support keeping the faster search profile and show no
clear startup penalty on that host. See the [qualification scope](../QUALIFICATION.md#bundled-command-tools).
