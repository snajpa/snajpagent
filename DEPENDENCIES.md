<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Dependency and vendoring inventory

For a first build, follow [Contributing](CONTRIBUTING.md#choose-a-build).
Use this inventory to reproduce a target, change a dependency or check which
parts of a build ship together.

| Build | Requirements |
| --- | --- |
| Development | [Nix](#native-nix-development), [machine tools](#optional-machine-tools), [workspace](#optional-vim-workspace), [skills](#skill-metadata), [Unicode](#unicode-text-data) |
| Files and media | [Office](#linked-office-import-native-development), [images](#image-token-bounds), [linked codecs](#linked-multimodal-dependencies-feature-branch), [adapters](#multimodal-development-adapters) |
| Audio and consoles | [Recognition and speech](#resident-recognition-and-speech), [SPICE](#spice-console) |
| Desktop and server | [Linux](#self-contained-linux-builds), [macOS](#macos-arm64-and-intel-cross-builds), [Windows](#experimental-native-windows-x86-64-and-arm64) |
| BSD | [FreeBSD](#freebsd-amd64), [OpenBSD](#openbsd-amd64), [NetBSD](#netbsd-multimedia-cross-builds) |
| Mobile | [iOS](#ios-development-builds), [Android](#android-arm64-development-builds) |
| Distribution | [Parallel builds](#parallel-production-matrix), [required matrix](RELEASE.md#required-matrix), [qualification](QUALIFICATION.md#release-qualification) |

## Bundled command tools

Portable builds and the Nix development shell link BusyBox 1.38.0 on Unix
and busybox-w32 FRP-6354-g5f09fb446 on Windows. The source URLs and SHA-256
pins for both ports and ripgrep 16.0.0 are in `native/toolbox/sources.json`.
The `busybox` directory under `share/snajpagent` contains the BusyBox license,
author credits, selected configuration and applet count. Include the source
archives, configuration and build adaptations when preparing corresponding
source. Each release includes the notices for its target.

`nix/toolbox.nix` selects the applet archives. On targets with ripgrep, Cargo
uses `native/toolbox/Cargo.lock` offline. Its static library also contains
resident speech where enabled. The native shell uses its pinned nixpkgs Rust;
cross builds use `nix/rust-binary-sources.json`. See [bundled command
tools](design/toolbox.md) for supported targets, runtime requirements and tests.
Plain make outside the development environment keeps the host shell unless
provided with `TOOLBOX_LIBS`. It downloads no command tools.

## Optional machine tools

Prefer unmodified upstream sources. When a maintained change requires a
fork, keep it under `snajpa` on GitHub, on its default `main` or `master`
branch. Rebase that branch on upstream for updates and pin the tested
commit and archive digest here.

The browser server and IRC use the existing Mbed TLS 3.6 libraries. Local
builds detect `mbedtls` with pkg-config. Set `WITH_TLS=1` to require this
support, `WITH_TLS=0` to omit it, and `TLS_CFLAGS` and `TLS_LIBS` for custom
paths. Use a thread-safe build with the client, server, X.509, PSA and
filesystem modules enabled. `./configure --without-ipmi` ignores a source
archive from the environment. `--without-tls` and `--minimal` disable both
features. Provider HTTPS continues to use libcurl.

Linux, macOS, BSD and Windows builds link the client and SFTP parts of libssh
0.12.2 (LGPL-2.1-or-later) with Mbed TLS. See `nix/ssh.nix` for the source,
flags and legacy SDK changes. For a local build, `make` detects libssh via
pkg-config. Configure also checks the headers and SFTP linkage.
Use `--with-ssh` to require it or `--without-ssh` to omit it.
Use `SSH_CFLAGS` and `SSH_LIBS` for a nonstandard installation.

Linux, macOS and Windows builds link selected IPMItool sources from
`d62a996c8bad` (BSD-style terms, see `LICENSE_SCOPE`). `nix/ipmi.nix` pins
the upstream archive and digest. For a local build set `IPMITOOL_ARCHIVE`
to the verified tarball's absolute path and `WITH_TLS=1`. The make rules
in `native/ipmi/ipmi.mk` select LAN, LAN+ and, on Linux, OpenIPMI. They
omit the CLI and replace the OpenSSL adapter with `src/ipmi_crypto.c` and
the existing Mbed TLS libraries. No installed ipmitool is needed. A local
build without the archive omits IPMI. Use `snajpagent -h` to check.
For an independent loopback test, run `python3 tests/ipmi_interop.py ./snajpagent`
with pyghmi 1.6.20 in a test environment. It simulates power and boot changes,
checks the managed tool, and exchanges serial data through a Vim workspace.

Linux and macOS releases also compile wireguard-lwip at `cfba91666590`
(BSD-3-Clause and the notices in `src/crypto`). `nix/wireguard.nix` pins
the upstream source archive and SHA-256. For a local build, set
`WIREGUARD_ARCHIVE` to the verified archive’s absolute path. The build
adapts the packet interface and peer table in `build/wireguard`.
The worker uses the system TUN or utun device and routing API. No
WireGuard command, kernel WireGuard driver or lwIP installation is needed.

The linked VNC client uses Mbed TLS (Apple RSA1 and classic VNC password
interop) and libpng/zlib (frame decoding and PNG output). It connects directly
or through the linked SSH client. Configure probes the three development libraries;
`--with-vnc` requires them and `--without-vnc` omits the client. Vendored X.Org
keysym data supply key names and Unicode mappings; see `LICENSE_SCOPE`.
See *Configured machines* in snajpagent(1).

## Native Nix development

`nix develop` and classic `nix-shell` use the same checked-in `flake.lock`,
tracking the `nixos-26.11` branch. The [development guide](nix/README.md)
covers entrypoints, native feature coverage and dependency updates.
`nix/development.nix` applies the same terminal, miniaudio, RTC source-clock,
SpeexDSP and Whisper patches used by the portable recipes. Rust speech sources
and Cargo dependencies retain their existing content pins. The shell supplies
the required compiler and linker flags, including the native C++ runtime.

The portable-release input remains pinned separately in `nix/nixpkgs.nix`.
The development updater only changes `flake.lock`; advancing the portable pin
still requires deliberate release-matrix qualification.

## Skill metadata

Every build profile links libyaml 0.2.5 (MIT license) for data-only parsing of
`SKILL.md` frontmatter and `agents/openai.yaml`. The application checks field
types, duplicate keys, aliases and tags after parsing. Skill loading has no
Python dependency. Install the system development package (`libyaml-dev` or
`yaml-devel`), or provide target `YAML_CFLAGS` and `YAML_LIBS`. Native builds use
the `yaml-0.1` pkg-config entry. Production recipes link the pinned static
library; Windows static consumers define `YAML_DECLARE_STATIC`.

Every build profile also links Zstandard (`libzstd`, BSD-3-Clause or GPL-2.0) for
offline session block compression and direct reads of optimized history. Ordinary
appends remain uncompressed. Native builds use the `libzstd` pkg-config entry;
install `libzstd-dev`/`libzstd-devel` or supply target `ZSTD_CFLAGS` and `ZSTD_LIBS`.
Production recipes explicitly link the pinned static library already present in
the network closure. Both session writers use level 3 without workers. The
private library keeps the fast and double-fast compressors and the full set of
decoders for session history, HTTP responses and the embedded CA bundle. The
build host uses its own full Zstandard executable to compress that bundle.

## Optional Vim workspace

`WITH_VM=1` builds the workspace reader, grid and Unicode helpers. Custom builds
can select `WITH_VM=0` or `./configure --without-vm` to omit those objects and
tables. The flag participates in the existing build-input fingerprint.

Workspace builds link `snajpagent-vterm`, based on libvterm 0.3.3 (MIT).
`nix/libvterm-source.nix` pins the upstream archive and applies
`nix/libvterm-frontend.patch`. Production recipes build the dependency separately.
The patch provides full grapheme cells, history/reflow, faint attributes, parser
filters and transactional allocation-failure handling. It uses the application's
Unicode declarations and resolves its Unicode calls against `src/unicode.c` at
final link, so both sides use the same segmentation and width implementation.

For native builds, unpack the pinned libvterm archive outside this source tree,
then run these commands from the unpacked directory. Replace `/path/to/snajpagent`
with this checkout and choose an installation prefix:

```sh
patch -p1 < /path/to/snajpagent/nix/libvterm-frontend.patch
cmake -S . -B build -DSNAG_UNICODE_HEADER=/path/to/snajpagent/src/unicode.h \
  -DCMAKE_INSTALL_PREFIX="$HOME/.local" -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build
cmake --install build
export PKG_CONFIG_PATH="$HOME/.local/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
```

Native builds use the `snajpagent-vterm` pkg-config entry, or target
`VTERM_CFLAGS` and `VTERM_LIBS`. Configure checks the private header ABI; the
application build checks linkage. An unpatched system libvterm is incompatible.
Redistribution must preserve the dependency's installed MIT license.

## Unicode text data

Vim workspace navigation and rendering use first-party Unicode 17 grapheme
segmentation and terminal-width helpers. `src/unicode_tables.inc` contains
compact property ranges generated from official UCD files; regeneration
checks the source hashes recorded in `tools/generate_unicode.py`. Normal builds
use the checked-in data offline. The official grapheme test fixture and generated
data retain Unicode-3.0 notices in `COPYING.UNICODE` and `LICENSE_SCOPE`.

## Linked Office import (native development)

LibreOffice is never bundled. `WITH_OFFICE=1` stays the default wherever a
LibreOfficeKit development input exists and links a separately installed
runtime; release artifacts instead take the commanded Office state
(`WITH_OFFICE=0` with `WITH_OFFICE_COMMANDS=1`), which links no Office library
and resolves an engine installed on the target when it runs. Nothing about that
state is silent: each artifact's state is recorded rather than degraded quietly.

`WITH_OFFICE=1` links LibreOfficeKit through `libsofficeapp`, libarchive 3.8.7
and libxml2 2.15.1. The current runtime is LibreOffice 25.2.6.2 from the pinned
nixpkgs source already used by `nix/portable.nix`; it is a native dependency,
not an installed executable invoked from PATH. `OFFICE_ROOT` selects its
`lib/libreoffice` directory including runtime components/configuration/fonts.
Absolute roots retain native-install behavior. Relative roots resolve from the
actual executable directory (for example `../lib/libreoffice` beside `bin/`),
independently of the conversion working directory. Such builds supply explicit
`OFFICE_CFLAGS` and `OFFICE_LIBS`; a relative root alone does not package the
runtime or make its dynamic dependencies relocatable.
The distribution recipes still need reconciliation with the all-linked
portable matrix. Linux musl recipes include static FFmpeg built-in codecs
(zlib enabled; network/programs/GPL-only codecs disabled), Poppler core/Splash, libpng,
libarchive, libxml2 and the pinned miniaudio header. LibreOffice's component
runtime and its dependencies still require portable packaging; these recipe
inputs alone do not produce a complete distribution. `WITH_OFFICE=0` without
`WITH_OFFICE_COMMANDS=1` supplies explicit unsupported-operation stubs for
custom builds.

The production FFmpeg builds keep every input demuxer, parser and decoder.
`src/av.c` supplies its own I/O callbacks and rejects nested opens. It needs
no FFmpeg URL handlers, two encoders (PNG and FLAC) and one output container
(FLAC). Keep the bitstream filters selected by those libraries, the filters
looked up by name during input processing and the null packet passthrough.
The static link drops unused functions and tables in the media, PDF and
voice libraries. Windows and BSD release builds
with LLD use safe identical code folding. Linux x86-64, ARM64 and PPC64LE
release builds pack relative relocations (RELR) for the bundled musl
startup code.

The Linux library-only FFmpeg profile runs upstream `testprogs fate`; the broad
`check` target also builds tools/examples requiring omitted avfilter/device
libraries. `nix/office-linux.nix` defines the headless static LibreOfficeKit
dependency build using the source's component registration; its archives,
runtime layout and application linkage still need build validation.
Static Poppler consumers retain Fontconfig/FreeType's ordered pkg-config
dependencies, including Expat, Brotli and bzip2. The patch applies to static
fontconfig builds; upstream test executables exercise the same link interface.
PDF rendering requires usable embedded or system fonts for visible text. Missing
fonts fail the page instead of retaining an incomplete rendering; blank pages
and invisible OCR text do not require a renderable font.
The Linux static Fontconfig build keeps `/etc/fonts` configuration and uses
`/usr/share/fonts` and `/usr/local/share/fonts` if that configuration is absent.
Its fallback font lookup does not depend on fonts in the build host's Nix store.

`src/office.c` runs one disposable child of the same binary through the existing
bounded child runner. `src/office_package.c` checks ZIP/XML before import;
sheet metadata and selection strings are released by LibreOffice's allocator,
keeping ownership within its runtime even when the client uses another CRT.
`src/office_confine.c` denies Linux network/exec syscalls and applies available
Landlock filesystem restrictions. POSIX workers install CPU/file/time limits,
a private working-directory lock and a fresh environment. Memory limits use
RLIMIT_AS where supported, RLIMIT_DATA on macOS/targets without RLIMIT_AS.
Linux installs a parent-death signal; other POSIX workers retain their own
60-second alarm if the parent disappears. Missing Landlock and unavailable
non-Linux OS confinement are labelled in results. Windows workers check job
CPU/memory limits, use a one-shot elapsed timer and keep the private-directory
lock; direct-argv launches apply job limits through the isolated broker too.
The Windows CRT/native environment receives the private paths/import settings
and retains only system-directory/hidden-drive entries from its input. Worker
stdout is binary and runtime file URLs handle drive/UNC/UTF-8 paths. Windows
output/scratch-size checks remain in the parent loop, without a per-write
filesystem quota. Portable dependency/runtime closure remains unfinished.
This is not a proof
that all parser vulnerabilities are confined. Macro execution is disabled by
the load call and active/external package features are rejected before loading.
A fresh `profile/user/registrymodifications.xcu` also disables macros, clears
trusted locations, blocks untrusted-referer links and sets Writer/Calc link
updates to Never (their configuration values differ). The pinned runtime's
load call leaves UpdateDocMode to configuration, so the profile is prepared
before LibreOfficeKit initialization. These settings complement package checks
without establishing a cross-platform parser sandbox.
The worker exits without invoking LibreOffice global teardown after synchronous
export; the native runtime crashed in teardown in a generated-file probe.
Sources and selected PDF/image derivatives stay in the existing asset store.
The worker independently applies its limits and clears its environment. Its
locked `office-work` directory has a 256 MiB per-conversion scratch limit;
the existing conversion loop checks profile/output growth, depth and entry
count at 50 ms checkpoints and before accepting output. Session
reopening/deletion removes unowned residue, preserving a surviving worker's
locked tree. Polling can overshoot before termination; see the manual's limits.

LibreOffice source is MPL-2.0 with secondary LGPL-3.0+ licensing and bundled
components have additional licenses. libarchive uses BSD terms; libxml2 uses
MIT terms. Preserve their exact runtime license notices in release packaging.
The unstable LOK rendering ABI requires matching headers and runtime.
`src/office_sheet.c` selects a named-by-number sheet and cell rectangle, waits
for the correlated GoToCell completion, validates its cursor, then exports
selected HTML as coordinate-labelled cells and renders the same tile via
libpng. Selected HTML is never executed. Merge spans and sparse/quoted cells
are checked by generated ODS/XLSX fixtures; a selection with ambiguous merged
boundaries fails instead of assigning guessed coordinates.

## Image token bounds

Image input is budgeted with one provider-generic nominal resized-image figure,
not a per-model table: the first-party client's own
`RESIZED_IMAGE_BYTES_ESTIMATE` of 7,373 bytes for every image that is not sent
at original detail (`codex-rs/core/src/context_manager/history.rs`). This
client fixes `detail=high` for prepared images, so provider-side resizing
bounds every image and the same figure applies on any provider, endpoint or
model without an operator rule. Canonical request bytes are counted one token
per byte here, so the nominal figure stays in the same byte domain and is
conservative relative to the provider client's 4-bytes/token conversion
(about 1,844 tokens). A `[model-limit] image_tokens` value declares a
provider-documented per-image ceiling and supersedes the generic figure. The
text bound excludes image URLs, uses canonical request bytes, and adds 1,024
request plus 32 per input-item tokens for framing. Request hashes still cover
the original data URLs. No input is downsampled or silently discarded by the
accounting fallback. The provider's reported input count remains authoritative
after each response, and billing/capacity responses remain provider authority.

## Linked multimodal dependencies (feature branch)

The minimal Linux Poppler build retains rendering and text extraction while
excluding command-line utilities and their unused gettext/Bash dependency.
Legacy FreeType consumers use its pkg-config metadata; generation of the optional
freetype-config shell helper is disabled while font and compression support remain.

Default native builds additionally use FFmpeg (libavformat, libavcodec,
libavutil, libswresample, libswscale), Poppler, libpng, and miniaudio.
Native subscription voice links libdatachannel and Opus
through their C APIs. `RTC_CFLAGS`/`RTC_LIBS` select nonstandard installations.
Portable builds use libjuice for ICE, plus DTLS and SRTP. BYOK uses libcurl
WebSockets. The production libcurl profile includes HTTP, HTTPS, WS and WSS
for provider requests, MCP, realtime voice and updates. It keeps proxy, TLS,
DNS, HTTP/2 and compression support. `WITH_AUDIO_DEVICE=0` disables audio
devices and native voice media.
Portable Linux voice and provider HTTPS share Mbed TLS with DTLS-SRTP enabled.
libSRTP uses Mbed TLS's AES-GCM implementation; libarchive is built with Nettle
cryptography. These libraries offer GPLv2-compatible license options for the
application's GPL-2.0-only distribution terms.
FFmpeg and Poppler are reached through narrow file-only adapters in `src/av.c`
and `src/pdf.cpp`; PDF requires C++20. The host Poppler 24 build uses the
legacy stream API, while the pinned macOS Poppler 25.10 build uses the newer
`unique_ptr` return type for `makeSubStream` and the `Object::null()` factory;
its other affected APIs retain the legacy shape. The
`HAVE_POPPLER_SUBSTREAM_UNIQUE_PTR=1` flag selects those Poppler 25.10 APIs,
and `HAVE_POPPLER_NEW_API=1` remains the Poppler 26 switch for the other API
changes. Miniaudio is compiled once in
`src/miniaudio.c` from its dependency header. The low-level device callback
moves native PCM and applies SpeexDSP 1.2.1 echo cancellation to duplex capture;
engine, resource manager, node graph and file decoders are disabled. SpeexDSP
uses BSD redistribution terms. Apply `nix/speexdsp-cold-residual.patch`, then
`nix/speexdsp-path-fit.patch`, to SpeexDSP 1.2.1 before building it. The first
preserves the residual-estimate API. The second fits a causal dominant echo path,
validates background proposals on subsequent frames, and avoids moving retained
reference spectra and completed FFT results. Its first-party helper uses the
project's GPL-2.0-only terms; upstream files retain their attribution. Both portable
voice recipes apply the patches. Native builds need the same patched library.
FFTW plans use `FFTW_ESTIMATE`; exhaustive planning would delay voice startup.
The Linux portable build uses a private FFTW planner for the 960-sample echo
window and power-of-two path fitting. It retains the scalar and SIMD kernels
for those sizes. Linux x86-64 and macOS production builds use full Rust LTO
for resident speech; development builds keep ThinLTO.
`AEC_CFLAGS`/`AEC_LIBS` select nonstandard paths; the default uses
`speexdsp` pkg-config metadata. Portable recipes build SpeexDSP with the
existing Autoconf builders and scalar DSP for the supported CPU baselines.
Cross-platform Speex builds regenerate Autotools files after applying source
patches. The generated libtool installation command omits OpenBSD ranlib's
timestamp-only `-t` option because LLVM ranlib rebuilds the archive index.
No third-party source is copied into the repository.

Supply the miniaudio header using `MINIAUDIO_CFLAGS=-I/PATH/TO/HEADERS` when
pkg-config metadata is unavailable. The selected source is
`https://github.com/mackron/miniaudio/archive/refs/tags/0.11.23.tar.gz`;
its upstream LICENSE offers Unlicense or MIT No Attribution. This integration
selects MIT No Attribution (MIT-0). Upstream's license applies to the header;
the first-party adapter remains GPL-2.0-only. FFmpeg's enabled components and
Poppler's GPL terms must be retained in each final release closure.

Apply `nix/miniaudio-duplex-underrun.patch`, `nix/miniaudio-capture-error.patch`,
`nix/miniaudio-duplex-resampling.patch`, `nix/miniaudio-playback-cache.patch`
and `nix/miniaudio-capture-clock.patch`, in that order, before compiling.
The underrun patch silences the unwritten backend-output tail when duplex capture
runs short, preserving the converted prefix and queued speech. The portable
recipes share this patch through `nix/miniaudio-source.nix`. Native builds must
point `MINIAUDIO_CFLAGS` at the patched header. Run `tests/test_audio_backend`
with device support enabled to check the real backend entry point without
opening physical devices. The capture patch reports conversion/ring failures
through a capture-error notification and returns their status to the backend
caller. The application closes forwarding on that notification. Filling the
ring exactly remains valid; only a failure to retain incoming source is an error.
The capture-clock patch detects missing or repeated intervals in valid CoreAudio
sample timestamps through the same notification. Device start and capture-device
replacement reset its timestamp comparison. No hardware clock is inferred when
the driver does not supply valid sample timestamps.
The resampling patch backports miniaudio 0.11.26's output-pointer and startup-padding
corrections from commit `877ea4a7c2601c7b0f2a44e83dfac42e6470fea6`. It preserves
output ordering across repeated conversion and computes capture padding in the
ring's sample rate. The pinned dependency and the other patches remain unchanged.
Run `tests/test_miniaudio_resampling` to check rate-dependent ring padding and the
blocking worker's partial conversions without initializing a context or device.
The playback-cache correction converts a device period to client-rate frames when
allocating the asynchronous output cache. This first-party correction avoids
excessive prefetch when the device rate exceeds the client rate. The backend test
checks cache units, pause/resume and complete converted output through the actual
application callback.

Portable Linux links ALSA and the PulseAudio client statically: musl's static
loader cannot load miniaudio's normal shared-library backends. The PulseAudio
client uses an existing server (including a compatible PipeWire Pulse server);
the agent does not start one. ALSA uses host configuration under
`/usr/share/alsa`, with its existing `ALSA_CONFIG_DIR` override. External shared
ALSA plugins cannot be loaded by the static binary. ALSA's LGPL-2.1-or-later and
the PulseAudio client's LGPL-2.1-or-later terms, plus the static libsndfile
dependency closure, belong in the release's source/relinking materials.

The macOS media recipe builds static FFmpeg file-codec libraries for the selected
SDK and deployment target, with zlib and pthreads. It uses a native compiler for
build-time generators and the target compiler for installed libraries. Network,
CLI programs, optional hardware frameworks and dependency autodetection are
disabled. Intermediate NASM objects retain their local symbols: llvm-strip -x
can corrupt their local-constant relocation indexes. The existing executable/dSYM
packaging performs final stripping after linking; SIMD code remains enabled.
Release links with ld64.lld fold identical functions where their addresses
can be shared and keep debug records for folded symbols.
Darwin archives use source-derived member names so C and architecture-specific
objects with identical basenames remain distinct during dSYM generation.
Miniaudio uses the existing CoreAudio/AudioToolbox route. Cross-builds
alone do not qualify playback/capture.

macOS PDF recipes link Poppler, FreeType, Fontconfig, Expat, libpng, libjpeg-turbo
and OpenJPEG statically, using the SDK's libc++ runtime. Fontconfig retains its
Darwin system/user font-directory fallback and `/etc/fonts` configuration.
When the implicit default configuration is absent, macOS uses that fallback
directly. Explicit `FONTCONFIG_FILE` and `FONTCONFIG_PATH` overrides retain
their diagnostics. Rendering still requires usable embedded or host fonts. The libpng generated
header uses the explicit target triple; JPEG assembly selects the native build
NASM and LLVM install-name tool. The existing static font metadata fix retains
transitive link dependencies.

macOS Office package checks also link static libarchive/libxml2 with zlib/iconv;
ZIP/Deflate and XML reader/thread support remain enabled, with optional archive
crypto backends and command-line tools omitted. These libraries leave the linked
LibreOffice runtime and its components as separate unfinished packaging work.

Windows media builds use static FFmpeg libraries and the existing winpthreads
runtime. External-library autodetection is disabled so the SDK cannot silently
enable Media Foundation or GPU backends. The pre-Vista recipe preserves its
selected OS baseline, validates UTF-16 before the older UTF-8 conversion call,
and obtains random bytes through CryptoAPI rather than importing BCrypt.
Modern Windows retains FFmpeg's native conversion and BCrypt paths.
The compatibility patch retains FFmpeg's LGPL-2.1-or-later terms.

Windows PDF builds link Poppler, FreeType, libpng, libjpeg-turbo and OpenJPEG
statically, using Poppler's native Windows font lookup. The legacy x64 build
uses the existing pthread-backed libc++ runtime. Its filesystem metadata read
uses the older handle-based API and retains 64-bit file sizes, identity,
timestamps and reparse-point classification. The pinned JPEG MinGW typedef
patch is corrected without changing its Windows boolean ABI; PNG and OpenJPEG
pkg-config corrections retain their actual static dependencies. These changes
are covered by build and synthetic regressions; Windows rendering fidelity and
oldest-OS execution still require runtime qualification.
The legacy recipe parses PDF subtype metadata and formats hexadecimal/base64
bytes directly, avoiding C++ regex/stream locale dependencies. Before/after
regressions preserve matching, warning and encoding behavior. The x64
media/PDF cross-link has no newer MSVCRT locale imports; this import check
does not establish runtime qualification on XP x64 or Server 2003.

Windows Office package checks use static libarchive and libxml2 alongside the
existing zlib and iconv libraries. The archive profile supplies ZIP/Deflate and
character conversion; it omits command-line programs, encrypted-archive crypto
backends and optional format libraries. The checker continues rejecting encrypted
packages and active/external content. XML reader and thread support stay enabled.
For legacy Windows, libxml2 uses the existing winpthreads initialization/TLS path
and silent ephemeral CryptoAPI for hash seeds; RNG failure remains fatal. Modern
Windows retains native threading and BCrypt. The dependency adaptation uses
libxml2's MIT and dict.c ISC terms. These libraries do not supply a LibreOffice
runtime or change its linked, same-executable worker model; portable Office
runtime closure remains unfinished.

`./configure` detects the toolchain and the four optional modalities and tunes
the tracked `config.mk`; a component it cannot find is disabled and reported,
and its `--require-*` option turns that absence into a clear failure. A distro
recipe's GNU packaging flags are accepted and noted: the standard directory and
Autoconf-style options are ignored, `--mandir` is a synonym for `--manprefix`,
and `--host=<this machine>` is treated as native, while the install layout stays
`--prefix` and `--manprefix`. An option the script does not know still exits 2
with the usage text and leaves the tracked `config.mk` byte-identical. Export
`PKG_CONFIG_PATH` for the build as well as for the probe: without it a probe
finds nothing and turns the tracked modality keys off. That export serves `make`
too, and a linked profile whose libraries sit outside the default search path
also needs a runpath on the test binaries, which the build recipe passes through
`LDFLAGS`. No Nix derivation invokes it, and the app derivations set
`dontConfigure` so stdenv's default phase cannot either: a sandbox probe would
find no dependency and turn the modalities off. The production platform recipes enable Vim workspaces, audio and video
processing, PDF support, device audio, SPICE and Office commands explicitly.
Plain `make` includes SPICE. Run `./configure` for the workspace and media probes.

Custom lean builds may set `WITH_AV=0`, `WITH_OFFICE=0`, or
`WITH_AUDIO_DEVICE=0`; `WITH_PDF=0` also requires `WITH_OFFICE=0` because Office
page validation/rendering uses Poppler. Official desktop releases never bundle a
runtime: they take the commanded engine (`WITH_OFFICE=0` with
`WITH_OFFICE_COMMANDS=1`), which links no Office library and resolves an engine
installed on the target, verified before use and reported when absent.
Historical closure descriptions below apply to the builds they describe.

This repository intentionally does **not** vendor third-party implementation
source. Ordinary native builds use first-party source plus platform/POSIX
interfaces, system libcurl, and system Jansson. That source policy is machine-checked
by `make depscheck`; the built executable closure is captured and validated by
`make depclosurecheck`, release evidence bundles are created/checked by
`make evidencebundle` and `make evidencecheck`, the evidence validators are
self-tested by `make evidencetoolcheck`, and those bundles can be checked by `make evidencematrixcheck`. Release
publication follows `RELEASE.md` and its current `PROD_TARGETS`, not the older
four-platform defaults in those optional tools.

On macOS, the closure check accepts executables whose runtime dependencies are
all system libraries. Universal binaries contribute dependencies from every
architecture slice; their repeated executable headings are not library paths.
Mixed-link development builds are checked as dynamic builds and still require
dynamic libcurl and Jansson dependencies.

Vendored third-party implementation source: none.

Vendored third-party header source: none.

The linked/runtime dependencies for a normal provider-capable build are:

| Dependency | Source in this tarball | How it is used |
|---|---|---|
| POSIX/libc/platform APIs and pthreads | system | terminal, files, processes, signals, memory allocation, and joined engine/presentation, IRC and updater owners (`-pthread`) |
| system Jansson | not vendored | strict JSON parsing, construction, and canonical event/request encoding |
| system libcurl | not vendored | bounded Responses create/count/compact/catalog, authentication and updater HTTPS transport |
| libcurl backend closure | not vendored | TLS, resolver, compression, HTTP, and other backends selected by the system libcurl build |
| tmux | not vendored; test-only | optional rendered-screen regression in `make check`; required by `make tmuxcheck` and `make terminallivecheck` |

## Resident recognition and speech

Portable Linux x86-64 and macOS 11 builds include the experimental resident voice
owner. Custom native builds select it with `WITH_RESIDENT_VOICE=1`. Runtime use
also requires an explicit conversation model and a separately prepared asset
bundle; see [native/speech/README.md](native/speech/README.md).

Whisper revision `79b11911d9d38c4be2fc7dc8b4efeff3324c090f` and its GGML backend
are built statically under the upstream MIT notice. Cross-builds disable host-specific
instruction selection, GPU backends, downloads and OpenMP. Mac builds use
Accelerate's original CBLAS ABI to retain macOS 11 compatibility; its newer ILP64
entrypoints require macOS 13.3. `nix/whisper-source.nix` pins the archive, and
`nix/whisper-flags.nix` records the common feature selection.
The source recipe applies `nix/whisper-abort-scheduler.patch` to forward recognition
cancellation into each computation backend. The upstream scheduler otherwise
checks cancellation only after the complete encoder or decoder graph.
`nix/whisper-vad-context.patch` supplies Silero's preceding 64 input samples to
each 512-sample window, retaining them across streaming calls and clearing them
with the recurrent state on reset. The pinned upstream reads the context size
but substitutes reflected current samples. Model weights and thresholds stay
unchanged.

The speech library uses the pinned Rust compiler and standard-library archives in
`nix/rust-binary-sources.json`. Cargo builds offline from the committed lock file
and checksum-verified sources. Local and portable preparations share
`native/speech/sources.json`. The adapter uses first-party tensor I/O and tokenizer
implementations; the reference Apache-only tensor and tokenizer crates are excluded.

With Nix available, `make native-voice-build-check` verifies dependency source
selection for both local trees and imported store paths. It checks that application
prose leaves the speech input unchanged and native source edits invalidate it.

Each target retains the resolved dependency graph, crate license texts and Rust
standard-library copyright inventory under `share/snajpagent`. Four upstream crate
archives omit their license texts; pinned supplements and provenance are under
`native/speech/licenses`. The notice collector rejects absent texts, changed
supplements and license paths outside their package. Universal Mac outputs retain
both architecture inventories. Release staging creates a target-specific notices
archive alongside the binary and symbols. Include that archive with distribution;
model and preset notices accompany the separately prepared assets.

## Multimodal development adapters

Audio/video decoding links FFmpeg libraries through `pkg-config` (libavformat,
libavcodec, libavutil, libswresample and libswscale). `WITH_AV=1` enables file decoding;
`WITH_AV=0` omits it for lean builds. `AV_CFLAGS`/`AV_LIBS`
accept cross-toolchain flags. PDF text and page rendering link Poppler's core
and libpng through a narrow C++20 adapter, using the existing retained-file
reader. `WITH_PDF=1` is the default; `WITH_PDF=0` omits PDF support without a
C++ compiler/runtime dependency. `CXX`, `CXXFLAGS`, `PDF_CFLAGS` and `PDF_LIBS`
select matching toolchain and library flags. Poppler's core API requires
matching build headers and libraries; the current pinned recipe uses 25.10.0.
The application does not invoke FFmpeg/Poppler executables for inspection.
FFmpeg is used only to generate local test fixtures.

Office/realtime dependencies and full portable static closure remain unfinished.
File-audio API adapters are implemented; real-provider qualification remains
outstanding. Decoder byte, output and cooperative cancellation bounds are not
an OS security sandbox or a guarantee against defects in third-party parsers.

Default desktop releases must link in and enable all modalities; build-time
modularity is for custom lean builds. That requirement has **not** yet been
satisfied by the subprocess adapters or the existing portable build recipes.

## SPICE console

The native `spice` client uses the same Mbed TLS crypto and libpng libraries
as the other desktop tools. Standalone recipes link the target archives. No
host viewer, Python environment, SPICE runtime, USB daemon or graphical
desktop is required. Native development builds need `libmbedtls-dev` and
`libpng-dev` (or equivalent), including libpng simplified write support.
`SPICE_CFLAGS` and `SPICE_LIBS` override the crypto flags.

For a smaller build,
use `./configure --without-spice` or `make WITH_SPICE=0`. `--minimal` disables
SPICE along with other features. `./configure --minimal --with-spice` keeps
the console without the Vim workspace or media decoders.

See **SPICE VM console** and **SPICE installation media and shared folders**
in the manual for QEMU options, guest setup and examples.

Use a ticketless private Unix socket, one 32-bit software display and
`streaming-video=off`. The client requests uncompressed bitmap updates;
unsupported rendering commands close the console instead of retaining
stale pixels. No guest address or host device is opened by the server.
For ISO insertion, add a free `usb-redir` device to the VM. For folders,
the guest needs an `org.spice-space.webdav.0` virtio port and `spice-webdavd`.
Folder sharing requires descriptor-relative file operations on the client.
The console works independently of these optional channels. Check each
connection with the `spice` tool's `list` action.

`make check` runs the tool fixture when built with SPICE. For the disposable
VM tests on Linux x86-64, set `SNAJPAGENT_TEST_QEMU` to a SPICE-enabled
`qemu-system-x86_64` with TCG, input event tracing, USB redirection and
SPICE ports. Use a client with both media features. The tests assemble a
boot sector with GNU `as` and `ld` and use private sockets with networking
off. With `genisoimage` installed, the optical boot test starts without a
floppy or disk and checks that the guest runs from the redirected ISO.
Run the tests separately with:

```sh
SNAJPAGENT_TEST_QEMU=/usr/bin/qemu-system-x86_64 python3 tests/test_spice.py ./snajpagent
```

## Self-contained Linux builds

Native POSIX builds and Linux release recipes select `_FILE_OFFSET_BITS=64`,
so 32-bit libc builds retain large-file seek/stat/truncate support. Keep that
feature macro when replacing CPPFLAGS. This does not enlarge a 32-bit address
space or claim that every old kernel supports modern time/thread APIs.

The Nix-built Linux release artifacts take the commanded Office state
(`WITH_OFFICE=0` with `WITH_OFFICE_COMMANDS=1`): no Office library is linked,
and the engine installed on the target is resolved when it runs. Linking that
closure's static LibreOfficeKit instead would put its archives into the
artifact, which is why the linked import stays a host-build choice, where
`WITH_OFFICE=1` loads a separately installed runtime through `OFFICE_ROOT`.

Terminal-size write requests preserve their unsigned 32-bit ioctl encoding
before conversion to the platform's request type. PowerPC Linux sets bit31;
musl accepts an `int`, while glibc and BSD accept `unsigned long`. This applies
to command PTYs, the session host and its attached-terminal relay.

The opt-in `make prod-linux-ppc32` recipe is outside the supported production
matrix and has no stable binary or update channel. It uses the pinned
big-endian PowerPC musl toolchain,
32-bit hard-float ABI and static compiler atomics for 64-bit shared state.
The static PIE embeds application libraries, TLS and trust roots and has no
ELF interpreter or shared-library dependency. Existing base/configuration/SSE/
IRC/tools tests and full-agent read-only, parallel-command, PTY, resume and TLS
checks run on Debian 8.11 / Linux 3.16.0-6-powerpc with QEMU's PowerPC 750 CPU.
The guest requires a working OS entropy source; pre-5.6 Linux `/dev/random`
can block when its pool is depleted. Earlier kernels, soft-float systems and
physical-system performance remain unmeasured.

`make prod-linux-ppc64le` uses the pinned musl POWER8 little-endian toolchain
and ELFv2 ABI. The static PIE embeds application libraries, TLS and trust
roots, and needs no ELF interpreter or shared libraries. Existing
base/configuration/SSE/IRC tests and full-agent read-only, parallel-command,
PTY, resume and TLS checks run on Alpine 3.22.5 / Linux 6.12.94 under QEMU's
POWER8 CPU. Earlier kernels, big-endian systems and pre-POWER8 processors need
separate qualification; physical-system performance remains unmeasured.

`make prod-linux-riscv64` uses the pinned RISC-V musl toolchain with an
RV64GC instruction baseline and LP64D ABI. Application libraries, TLS and
trust roots are embedded. The static PIE needs no ELF interpreter or shared
libraries; archive symbols bind locally so allocator callbacks use relative
startup relocations. Existing base/configuration/SSE/IRC tests and full-agent
read-only, parallel-command, PTY, resume and TLS checks run on Alpine 3.22.5
with Linux 6.12.94 under QEMU's RV64 CPU. Earlier kernels and physical-board
performance remain unmeasured.

`make prod-linux-armv6` uses the pinned `muslpi` toolchain for an ARMv6KZ/VFPv2
hard-float baseline. One static PIE covers ARMv6 Raspberry Pi 1/Zero-class
systems and ARMv7; application libraries, TLS and trust roots are embedded.
It requires a Linux hard-float environment and the native shell/tool commands
used by the agent. It has no separate interpreter or shared-library dependency.
Soft-float userlands and older kernels need separate qualification.

The same binary runs on local Alpine 3.22.5 ARM1176 and Cortex-A7 guests.
The Raspberry Pi QEMU guest uses the original Alpine kernel/userland with a
device tree adapted for unimplemented power and SD-DMA hardware, and QEMU's
instruction-counted clock for reliable timer interrupts. These are emulator
settings; they do not establish physical-board performance. Musl carries
separate ARMv6/ARMv7 atomic routines and selects them from the kernel's CPU
capabilities at startup, so its merged ELF instruction attributes include
routines above the executable's baseline.

`make prod-linux-i686` builds the full 32-bit static agent, linked non-PIE because
the pinned FFmpeg's CELT SIMD object carries absolute relocations that a static-PIE
link refuses, with the same
application libraries and compressed embedded roots. It uses an i686 baseline,
64-bit musl file offsets/time_t, and no required extra runtime libraries.
Existing static units and TLS work under Pentium II/III CPU emulation, without
SSE/SSE2; actual guest tests run on Alpine 3.22.5 x86 / Linux 6.12.94 with its
own SSE2-capable CPU requirement. Guest RO, parallel commands and POSIX PTY
provider round trips pass. This is not Linux 2.4 or every earlier kernel
qualification; use the separate legacy target below for that runtime.
Output is `build/matrix/linux-i686/bin/snajpagent`, with optional matching
symbols in `.debug/`. A 32-bit process still has a 32-bit address space.

`make prod-linux-i686-legacy` builds a static **non-PIE** executable at
`build/matrix/linux-i686-legacy/bin/snajpagent`, with optional matching symbols
in `.debug/`. It retains the application libraries, embedded roots and UTF-8
locale tables but uses uClibc-ng 1.0.55/LinuxThreads and GCC 14.3 TLS emulation.
No compiler, locale package, certificate sidecar or third-party runtime library
is needed on the destination. Use `LANG=en_US.UTF-8` if its current locale name
is unavailable. Prefer the modern musl static-PIE target where it runs:
it retains address randomization and its modern thread runtime.

Actual Debian Sarge Linux **2.4.27-3-386**, on QEMU Pentium III, passes base and
IRC units plus production RO list/read/grep and denied-write enforcement,
overlapping commands, POSIX PTY, interactive resume/exit, TLS trust/name checks
and a hostname-based local provider connection. This is not every 2.4 release
or paid live-provider qualification. Working procfs and secure OS entropy are
required; PTY commands also require devpts. No guest test helper is part of
the executable.

The legacy recipe keeps native calls first, with runtime fallbacks for metadata,
rename and flagged sockets. Nonblocking/close-on-exec socket flags are set with
checked `fcntl` operations only after the kernel rejects their atomic form;
that old-kernel setup is not atomic. The clock adapter first tries available
kernel clocks; otherwise realtime uses the old gettimeofday syscall and
monotonic time uses `/proc/uptime`, at 10 ms resolution. It extends the standard
i386 100 Hz jiffies wrap and clamps late samples; unambiguous extension requires
samples less than half a wrap apart (about 248 days). It never substitutes
wall-clock time for monotonic time.

GCC's existing pthread-key TLS emulation keeps real per-thread state; static
link roots retain its required pthread callbacks. The narrow dependency patches
retain their upstream LGPL terms in `LICENSE_SCOPE`. Preserve the matching
uClibc source/patches and GCC runtime notices/relinking materials when distributing
this executable. The compiler and stable SDK are cached independently of
implementation-only runtime libc corrections.

`make prod-linux-x86_64` explicitly uses the pinned nixpkgs revision in
`nix/portable.nix`. Its independent Nix build does not replace the ordinary
host binary or objects. The executable statically links musl, Jansson and
libcurl with Mbed TLS; DNS (c-ares), IDN (libidn2/libunistring), HTTP/2 and
gzip/Brotli/Zstd support remain available. No third-party shared libraries,
Nix installation or certificate sidecar are required on the destination.
This is distinct from the smaller native executable, which uses system libraries.

The Curl/Mbed TLS write patch belongs to the target application libraries in
each platform recipe. The shared source-mirror overlay preserves upstream build
tools, including CMake and LLVM, so these runtime patches retain the pinned
compiler cache identity.

The shared Linux recipe selects libcurl's existing nonblocking pipe-and-fcntl
wakeup backend. Its eventfd/pipe2 branches assume those syscalls exist at runtime;
on older kernels their failure can surface as a misleading out-of-memory error
from multi-handle initialization. Wakeup and asynchronous DNS remain enabled;
the compatible backend requires no extra runtime library or binary variant.
Close-on-exec setup on this legacy-capable pipe path is not atomic.

The x86-64 artifact has also been exercised on Debian Sarge's
Linux 2.6.8-12-amd64-generic: descriptor/filesystem checks, internal read-only
tools, parallel commands, PTY, session resume and TLS trust/hostname checks.
The shared clock fallback extends that same static-PIE artifact to CentOS
3.9's backported **2.4.21-50.EL x86_64** kernel. Its base/IRC units, production
RO enforcement, parallel commands, PTY, resume, TLS verification and hostname
connection were exercised in local QEMU. Kernel coverage is specific to those
releases; the x86-64 build count and file size are unchanged.
Native missing-syscall fallbacks preserve an unreaped process-group leader
using checked procfs child state. A working procfs and OS entropy source
are required: Mbed TLS retains its secure `/dev/random` source, which can
block on pre-5.6 Linux when entropy is depleted, even after initial seeding.
For x86-64 and legacy i686, absent kernel clocks select the `/proc/uptime`
fallback described above. Musl's EINVAL translation is checked against the
raw syscall; the fallback requires kernel ENOSYS.

The TLS CA input is nixpkgs' pinned Mozilla/NSS standard-PEM export. It is
embedded at build time, never fetched on startup. `SSL_CERT_FILE` explicitly
replaces it for provider and login/refresh connections, including HTTPS proxies.
Portable builds compress these exact PEM bytes with pinned Zstd and decode
them in memory using the decoder already linked for HTTP content encoding.
Both origin and proxy trust receive owned copies; malformed embedded data
fails closed. This adds no runtime library or certificate-file dependency,
does not change root selection, and leaves the explicit file override intact.
Certificate-chain and hostname verification remain enabled. The standard-PEM
export is used because Mbed TLS does not read OpenSSL's auxiliary trusted-PEM
format; do not blindly convert auxiliary records into additional trusted roots.
Future releases must update the pinned trust/dependency inputs deliberately.

The static artifact's linkage is inspected directly with `file` and `readelf`:
it must have no ELF interpreter or dynamic dependencies. Static PIE retains
address randomization; its self-relocation dynamic section is not a shared
library dependency. The existing
`make depclosurecheck` is for the ordinary system-library build, not proof of
static TLS or application behavior. Functional tests and real execution are
still required; an empty dynamic dependency list is not feature qualification.

Select Mbed TLS's GPL-2.0-or-later license option with this GPL-2.0-only
application. libidn2 and libunistring also offer GPLv2-compatible options;
libunistring 1.4.1's upstream README explicitly documents its dual license even
though nixpkgs metadata lists LGPLv3 only. Preserve upstream notices, the
Mozilla certificate-data license, and corresponding source/build instructions
when redistributing a linked executable. Pinned dependencies live in the Nix
store; external non-Nix media/SDK inputs belong in the ignored `.assets-cache/`.

## FreeBSD amd64

`make prod-freebsd-amd64` builds the executable at
`build/matrix/freebsd-amd64/bin/snajpagent`, with matching symbols in `.debug`.
The pinned 8.4 release disc supplies system libraries, CRT and headers;
the same pinned application libraries and embedded roots used by other targets
are cross-built with LLVM. Application dependencies and libutil are static;
the AV/PDF/audio build imports native `libc.so.7`, `libthr.so.3` and the
`libgcc_s.so.1` exception unwinder, loaded by
`/libexec/ld-elf.so.1`. Native libc handles the host release's locale-data format;
8.4's static libc cannot load 14.4's UTF-8 locale data. Keep threading dynamic
with libc rather than mixing the old static and native shared thread runtimes.
The executable is non-PIE at this old ABI baseline. Third-party notices include
the FreeBSD base components and their GCC runtime licensing alongside the
application dependency notices.

The multimedia source recipe adds static FFmpeg file-codec libraries and
miniaudio's OSS backend, using the same native shared threading/libc boundary.
`static_assert` maps to the compiler's `_Static_assert` for older system headers;
failed compile-time assertions remain errors. The legacy FFmpeg profile supplies
missing C99 min/max functions in its existing libm compatibility header, preserving
NaN, infinity and signed-zero behavior. Its memory allocator keeps old FreeBSD
math declarations visible. Legacy compiler flags prevent `pow(2, x)` and
`powf(2, x)` from becoming calls to unavailable `exp2`/`exp2f` symbols.
Capture/playback links the libc dynamic-loader API
without a separate libdl. Retained-file checks use FreeBSD's nanosecond stat fields.

For OSS3 headers without inventory/version ioctls, the dependency reports only
the accessible default `/dev/dsp` node; native formats and version remain unknown
until supported queries or device initialization supply them. Format, channels
and sample rate are still negotiated by the existing OSS backend when the user
starts capture or playback. OSS4 inventory behavior stays intact. These dependency
adaptations preserve the OSS backend; physical audio qualification remains open.

Static libarchive and libxml2 supply the Office package checker, with zlib, iconv
and the existing SDK libmd archive. The libmd path is explicit because CMake
otherwise misses the SDK library during digest probes. Package-reader links
retain native threading/libc. Office runs from a separately installed runtime
whose root is verified before loading; target runtime qualification remains open.

Actual FreeBSD 8.4 and 14.4 amd64 qualification covers base and IRC tests, internal
read-only inspection and denied writes, parallel commands, PTY output/status,
interactive resume and TLS distrust/trust/hostname checks with local fixtures.
Other releases remain unverified.
The platform layer uses native PTYs, non-reaping `waitpid` polling, `fsync`
and the kernel random device. Directory streams preserve caller descriptor
ownership across older libc failure paths. Native GNU make builds select BSD
API declarations and libutil automatically. Use a UTF-8 locale and mounted
devfs; the qualification guest used `en_US.UTF-8` and UFS for large sparse files.

The 8.4 PDF recipe links static Poppler, PNG, FreeType, Expat, fontconfig, JPEG
and OpenJPEG. Host fonts come from `/usr/local/etc/fonts` configuration and the
standard `/usr/local/share/fonts` and `/usr/X11R6/lib/X11/fonts` directories.
The shared `nix/bsd-cxx.nix` recipe builds the GCC 14.3.0 libstdc++ archive with
Clang against the selected SDK;
both 8.4 and 5.1 archive builds pass. It uses the generic
locale backend and the native POSIX thread implementation. The build retains
native wide-character classification, enables real gthread feature probes and
avoids conflicting static-library defaults. A C++20 sample using span, threads,
mutexes, exceptions and wide streams cross-links with only `libm.so.5`,
`libgcc_s.so.1`, `libthr.so.3` and `libc.so.7`, without a runtime search path.
The 8.4 AV/PDF/audio application also cross-links and has matching debug symbols;
its import list is recorded above. Neither artifact was target-executed. The 5.1
AV/PDF/audio application also cross-links, importing only libc_r.so.5 and libc.so.5
through `/usr/libexec/ld-elf.so.1`, with matching debug symbols and no runtime search
path. These application checks explicitly exclude Office, which runs from a
LibreOffice runtime installed on the target and verified before loading. Legacy
Expat uses
the SDK's arc4random implementation; its optional /dev/urandom reader requires
O_CLOEXEC, which the 5.1 SDK lacks.
OpenJPEG's legacy rounding wrapper uses Clang's lrintf builtin, which emits the
amd64 conversion instruction and preserves its floating-point rounding mode.
Poppler's text-selection min/max operations also use compiler builtins on the
legacy SDK, retaining NaN handling without importing absent C99 math symbols.
The legacy application's C++ compilation removes `_XOPEN_SOURCE` to expose the
SDK's existing math declarations to the matching runtime headers. C compilation
keeps its POSIX/XSI feature settings.
The 5.1 C++ build registers process-exit destructors through atexit and uses the
SDK's original exception APIs. Its rethrow path distinguishes ordinary exceptions
from forced unwinds, and instruction-pointer lookup uses the existing GetIP
fallback. Poppler keeps native pow calls when the SDK lacks exp2.
The same runtime recipe builds on NetBSD 5.2.3 and OpenBSD 5.9. Production legacy
NetBSD uses the 2.0 SDK; that runtime and OpenBSD 3.5 remain in development.
The older BSD headers omit `strnlen` and, for some ABIs, `EBADMSG` and
`PRIu64`: checkpoint text encoding uses bounded `memchr`; terminal upload
formats explicitly cast 64-bit unsigned integers and report digest failures
through the existing portable `EPROTO` error path.

### FreeBSD 5.1/5.5 legacy target

`make prod-freebsd-amd64-legacy` builds the full agent against the pinned 5.1
mini-install disc into `build/matrix/freebsd-amd64-legacy/bin/snajpagent`, with
matching symbols in `.debug`. Application libraries and libutil are static;
only native `libc.so.5` and `libc_r.so.5` are imported through
`/usr/libexec/ld-elf.so.1`. This is a separate ABI from the 8.4-based output, which remains available for 8.4 and 14.4.
The old compiler driver uses the release's actual CRT and libgcc ordering;
these runtimes predate crtbeginT.o, libgcc_eh and stack-protector support.
The legacy executable is non-PIE and has a non-executable stack.

The legacy target includes Gnulib's static UTF-8 regex and libunistring width
support, shared with the Windows recipe, and runs with the C character locale.
It needs no installed UTF-8 locale data. The derived SDK broadens the original
GCC-3-only attribute declarations for Clang. LLVM compiler-rt supplies 128-bit
unsigned division under Apache-2.0 WITH LLVM-exception; preserve those notices.
Compiler stack realignment accommodates the first amd64 libc_r thread ABI.
The target's join adapter waits for a joinable thread to leave libc_r's active
list before native status collection, avoiding its lost live-join notification.
The 5.1 archive provides a publisher MD5; the recipe's SHA256 pins the bytes
retrieved over official HTTPS and checked against that legacy digest.

Actual 5.1 and 5.5 amd64 QEMU qualification covers the full agent's read-only tools
and denied writes, interdependent parallel commands, PTY output/exit status,
interactive history/resume, TLS distrust/explicit trust and hostname checks.
Base, IRC and SSE units pass, including descriptor-relative operations,
same-parent directory rename, sparse files, Unicode, threads, terminal modes,
and repeated non-reaping child-exit observation. Other releases remain
unverified for this legacy artifact.

Pre-8 builds retain validated paths for managed directory descriptors and
reopen directory streams with identity checks. Closed/reused descriptors are
pruned on subsequent cache access. Same-parent renames can be rediscovered;
a move to a different parent requires reopening the directory. These pathname
fallbacks have an external rename race between validation and access. Avoid
concurrent renames of workspace/state directories; no process-wide cwd changes
or external filesystem helpers are used. Close-on-exec setup is non-atomic on
these kernels. Native at-family APIs remain selected on newer build baselines.

For old kernels lacking non-reaping wait flags, process-list snapshots preserve
child ownership. PID and parentage are checked before interpreting the old
zombie representation. FreeBSD 5.1 omits zombie PIDs, so it also accepts the
child-owned process group with matching parentage; the owner still collects
status with waitpid. Source checks and the focused tests cover this path independently of full-agent
qualification. The old libc realpath call uses a caller-owned buffer and checks
that the original path exists before normalization.

## OpenBSD amd64

`make prod-openbsd-amd64` builds the OpenBSD 7.9 executable at
`build/matrix/openbsd-amd64/bin/snajpagent`, with matching symbols in `.debug`.
The SHA-256-pinned official installation image supplies the native headers,
startup objects and OS libraries. The PIE executable imports only
`libc.so.103.0` and `libpthread.so.28.1`, with `/usr/libexec/ld.so` as its loader.
Application dependencies, libutil, the Unicode regex/width engine and compressed
CA bundle are static. Other OpenBSD releases require separate ABI qualification.

The shared Gnulib regex recipe uses its UTF-8 decoder and encoder replacements
and libunistring with the C character locale. This preserves non-ASCII matching,
case-folding and character classes independently of native libc regex. The
SDK-only unversioned library aliases serve the cross-linker; the executable
retains native versioned imports and requires no runtime aliases. Cross-build
helpers run on the build host; native startup/runtime bytes come from the SDK.
Preserve the base-system and dependency notices when redistributing.

The multimedia source recipe adds static FFmpeg file-codec libraries and the
pinned miniaudio header while retaining native pthread/libc imports. Audio uses
the system dynamic-loader API without libdl. OpenBSD 7.9 media/audio application
cross-linking has been checked with PDF/Office disabled; it establishes no
physical-device or target-runtime qualification. Legacy FFmpeg maps missing
`static_assert` macros to the compiler keyword and includes standard pthread
declarations before old `pthread_np.h`. OpenBSD 5.9's intermediate audio(4)
API uses per-direction block sizes and pause controls. Device initialization
stays paused, explicit start unpauses, and stop clears buffered data through
native pause semantics without a blocking drain. A failed duplex playback start
repauses capture. Both sndio and direct audio remain available. sndio capture
returns only complete received frames, completing a split frame before returning
a short read. Blocking playback fails on a short write instead of claiming the
whole buffer played. BSD PDF/Office runtime closure remains unfinished; cross-links
and mocked lifecycle checks do not qualify physical audio.
Retained-file snapshots use the BSD nanosecond stat fields, including the
OpenBSD 3.5 layout, to detect source changes during media preparation.
The OpenBSD 3.5 device dependency uses its existing unsupported wide-file path
when the OS lacks `wchar.h`/`wcsrtombs`, and accepts empty pthread stack-size
feature macros. It keeps normal-priority pthread creation on 3.5, whose libraries
lack the declared scheduler priority-range functions; stack-size attributes and
thread errors remain intact. Application file decoding remains in FFmpeg;
miniaudio's engine and file decoders are disabled. Full application portability
and device qualification remain separate. The media adapter uses
the compiler finite-value check when the native math header lacks `isfinite`,
preserving rejection of NaN and infinite dimensions, durations and positions.
Disposable Office workers use `_exit` to preserve immediate termination without
global runtime destructors on legacy libc.
The early FFmpeg compatibility include wraps the native `inttypes.h` and supplies
missing C99 format macros from Clang's target ABI, keeping 64-bit and pointer
widths distinct. Direct codec includes use this same owner. Existing system
definitions and printf/scanf implementations remain unchanged.
The HLS start-offset parser uses native `strtod` and double precision on this
early target, which lacks `strtof`; signed fractional offsets remain supported.
The shared legacy FFmpeg min/max compatibility uses available `copysign` to
preserve signed zero without requiring a `signbit` macro. Early OpenBSD also
keeps `pow`/`powf` calls from becoming unavailable `exp2` imports.
Missing `isnormal` uses the compiler classification builtin, including subnormals.
The allocator retains native BSD math declarations hidden by `_XOPEN_SOURCE`.
Timestamp formatting compares zero directly where `fpclassify` is unavailable.
FFmpeg reuses the application's exported Gnulib `errno.h` through a dependency-local
include directory, supplying missing `EILSEQ` and `ENOTSUP` without importing
unrelated Gnulib wrappers or changing native error definitions.

Static libarchive/libxml2 with zlib and iconv supply Office package checks.
Office runs from a separately installed runtime, verified before loading. On
early OpenBSD,
libarchive's existing wide-string length/copy fallbacks are shared with its ACL
and path code, with a missing wide-character search fallback in the same owner.
Missing `ENOTSUP` maps to native `EOPNOTSUPP`, and `EOVERFLOW` to native `ERANGE`,
preserving unsupported/range failures; unsigned
ZIP diagnostics use the existing integer-size-based format fallback. NTFS time
conversion uses equivalent signed division/remainder where `lldiv` is absent.
Missing `strtoimax` uses native `strtoll` after a compile-time width check. ZIP
filename flags use existing libcharset detection when native `CODESET` is absent. These
compatibility adaptations do not qualify Office import or target execution.

The OpenBSD 7.9 PDF recipe supplies static Poppler, libpng, FreeType,
Fontconfig/Expat, JPEG and OpenJPEG, using the SDK's native libc++/libc++abi.
Fontconfig reads `/etc/fonts` and uses native X11 font directories rather than
build-host fonts; static FreeType metadata retains libpng's private math linkage.
The AV/PDF/audio application cross-links with only native libc++/libc++abi,
pthread and libc imports and no runtime search path; Office is excluded. No
target executable was run. The 5.9 recipe uses the shared static GCC 14 C++
runtime. Its AV/PDF/audio application also cross-links, with matching symbols,
only native libc/pthread imports and no runtime search path; Office is excluded.

The 3.5 OpenJPEG recipe supplies its missing integer-format macros from Clang's
target ABI, matching the file-codec compatibility definitions. Fontconfig's
atomic-file fallback recognizes the SDK's native EOPNOTSUPP error.
Application printf aliases apply to C translation units; the C++ PDF adapter
retains native declarations required by the standard library's cstdio header.

The 3.5 C++ runtime uses compatible stdio declarations, native varargs and the
SDK's GetIP/atexit interfaces. Signal declarations retain C linkage across the
SDK's headers. Its missing C++ error conditions use GNU errno-h's
distinct portable identifiers and matching messages; native error values are
preserved. The shared early-BSD C++ header maps old GCC NaN predicate spellings
to Clang's type-generic predicate. Poppler uses the shared early-BSD compiler
predicates where the SDK omits standard C++ math declarations. Full 3.5 PDF
application linkage passes with AV and native audio, matching debug symbols,
only libc.so.30.3/libpthread.so.2.4 imports and no runtime search path.
Office is excluded from that diagnostic; the executable was not target-run.

Session redraw uses the portable foreground-process-group query, which verifies
that the owned slave is the caller's controlling terminal. This retains the
ownership check on OpenBSD 3.5, whose terminal API lacks `tcgetsid`.

OpenBSD 3.5 media/audio application cross-linking and static ZIP/XML package
checks pass with native libc/pthread imports and no runtime search path. The
application check excludes PDF and Office import; their complete runtime closure
and physical audio qualification remain unfinished. No target executable was
run for these media/package checks.

OpenBSD 7.9 qualification covers base/IRC/SSE tests, internal read-only
inspection and denied writes, parallel commands, PTY execution, durable resume,
and TLS trust and hostname checks with local fixtures. The IRC capacity test
raises its own descriptor soft limit to 256 because it holds both endpoints of
64 connections in one process. Ordinary agent checks use the default limit.

### OpenBSD 5.9 legacy ABI

`make prod-openbsd-amd64-legacy` uses the pinned 5.9 installation image and
requires `libc.so.84.2`, `libpthread.so.20.1` and `/usr/libexec/ld.so`.
The 5.9 executable fails to load on 7.9 because that libc ABI is absent; the
separate output preserves both release runtimes without installing old libraries.
Application libraries and Unicode support remain static, with PIE, stack
protection and a non-executable stack. Matching symbols accompany the executable.

Clang uses emulated thread-local storage at this target. The build includes
LLVM compiler-rt's thread-local storage and 128-bit division support and the
native GCC runtime archive. Preserve their licenses with the base-system and
application dependency notices. The old system-header macro warning is scoped
to this build; all other compiler warnings remain errors.

The process adapter observes child exit through the native process query,
validating PID and parentage before checking zombie status. The owning command
retains the final `waitpid` and exit status. Actual 5.9 checks cover the base,
IRC and SSE suites, read-only enforcement, parallel commands, PTY exit status,
interactive history/resume and TLS trust and hostname verification.

### OpenBSD 3.5

`make prod-openbsd-amd64-early` builds the separate 3.5 ABI using its native
base/compiler sets. It requires `libc.so.30.3`, `libpthread.so.2.4` and
`/usr/libexec/ld.so`; the same executable cannot load on 5.9. Application
libraries, Unicode, CA data and compiler support remain static. Matching
symbols accompany the non-PIE executable. Its native startup objects and
stack-protector ABI predate the modern hardening used by the 5.9/7.9 targets;
this build uses a non-executable stack, without compiler stack protection.
The archive provides publisher MD5 checksums; the recipe pins locally verified
SHA-256 values. No cryptographic publisher signature is claimed for these sets.

The early C compiler retains GNU89 extern-inline semantics for the native
headers and avoids synthesizing calls to absent `wcslen`. The existing Gnulib
closure supplies LGPLv2-compatible `snprintf`/`vsnprintf` and missing errno
values. First-party stream adapters use that formatter for `printf`/`fprintf`.
Modern POSIX-format modules with incompatible licensing are excluded. Native
`/dev/urandom` supplies both application and TLS entropy; `/dev/random` returns
EIO on the exercised 3.5 installation. Optional zstd trace hooks are disabled
because the old loader reports unresolved weak hooks.
The client-terminal wrapper checks that `STY` was removed before spawning its
child, supporting the legacy void-returning `unsetenv` without losing the
GNU screen backend-isolation check.

Filesystem operations use the validated pathname fallback: directory identity
and no-follow checks remain, but external rename races and non-atomic close-on-
exec setup remain possible. Moves across parents require reopening a directory.
Child exit observation uses native `KERN_PROC2` with PID/parent verification,
leaving the final status to its owner. Native filesystem calls receive explicit
negative-length checks. Base/configuration/SSE/IRC tests and full-agent read-only,
parallel, PTY, durable/interactive resume and TLS trust/hostname checks run on 3.5.
The IRC test re-executes after raising its descriptor limit because this
libpthread sizes its descriptor table before `main`; ordinary agent checks use
the default soft limit of 128. No product limit is silently raised.

## NetBSD multimedia cross-builds

The NetBSD 10.1 and 2.0 source targets use the same pinned static FFmpeg file-codec
profile as the other BSD builds, with native build-host generators and target
zlib/pthread libraries. FFmpeg network protocols, programs, devices, filters and
autodetected optional libraries are disabled. The early math compatibility keeps
missing min/max and optimized exponent operations within the existing libm ABI.
Old system assertions use the compiler keyword; legacy emulated TLS remains
owned by the existing compiler-rt recipe. The early HLS parser reuses native
`strtod` and double precision where `strtof` is absent, retaining signed fractional
time offsets.

The pinned miniaudio low-level adapter compiles against both SDKs. On NetBSD
without native POSIX priority scheduling, it leaves audio threads at normal
priority instead of calling the unavailable scheduler-policy setter. Thread
creation and its existing stack-size/error handling remain unchanged. Audio uses the
native loader API without a separate libdl. Retained snapshots use native BSD
nanosecond stat fields on both versions. Media/audio application cross-links pass
for both SDKs with native libc/pthread imports and no runtime search path;
those builds exclude PDF and Office import. They do not qualify physical devices
or target execution.

Static libarchive/libxml2 with zlib/iconv supply the Office package reader.
The package-checker cross-links pass against both SDKs using native libc/pthread
imports. The NetBSD 10.1 PDF recipe adds static Poppler, PNG, FreeType,
Fontconfig/Expat, JPEG and OpenJPEG, using native libstdc++/libm/libgcc_s.
Fontconfig uses `/etc/fonts` and native X11 font directories. Static FreeType
metadata retains private PNG math linkage. The AV/PDF/audio application cross-links
with native libstdc++/libgcc_s/pthread/libc imports and no runtime search path,
with Office excluded at compile time. No target executable was run. Legacy PDF
closure remains in progress; LibreOffice is resolved from a separately installed
runtime and is never bundled.

The legacy C++ runtime recipe uses GCC's portable character classification over
native libc functions. NetBSD 5.2.3 exposes an 8-bit ctype table; GCC 14's native
NetBSD port expects the later 16-bit table ABI. Classification and case conversion
pass unsigned-byte values to libc, including when plain char is signed.
The C++ and PDF library builds pass. Final application binding work selects the
SDK's GetIP exception interface and preserves pow calls instead of importing
absent exp2 symbols. Expat uses native arc4random on the legacy SDK.
Those library checks use 5.2.3; the production legacy target uses 2.0. Its C++
compilation suppresses the SDK's C wchar_t typedef macro after loading the native
machine type definitions. The compiler's wchar_t type supplies the same ABI.
The 2.0 C++ and PDF archives build. Its PDF dependencies use native compiler math
operations where the old libm lacks lrintf, fmin, fmax or exp2. The shared
early-BSD Poppler adaptations also handle the SDK's function-like math macros.
The application validates PDF page dimensions with bounded comparisons, retaining
NaN and infinity rejection without depending on those macros.
The 2.0 AV/PDF/audio application cross-links with matching debug symbols,
only libgcc_s.so.1/libpthread.so.0/libc.so.12 imports and no runtime search path.
Office is excluded from that diagnostic; target execution remains unqualified.

## macOS ARM64 and Intel cross-builds

`make prod-macos-arm64` and `make prod-macos-x86_64` use the same pinned upstream dependency sources via
`nix/macos.nix`, Linux-hosted LLVM 21.1.7 and the fixed-output Apple SDK 15.5
recipe from nixpkgs. The deployment target is macOS 11. The entire application
dependency stack, including GNU iconv/libunistring/libidn2, is static; the
linked artifact uses only `/usr/lib/libSystem.B.dylib`. macOS 14/15's system
iconv has known libunistring incompatibilities, so it is not substituted for
the static GNU implementation. SDK declarations do not prove old-OS symbol
availability: compile with availability warnings as errors and select genuine
upstream missing-symbol fallbacks where necessary.

LLVM's Mach-O linker creates an ad-hoc signature for ARM64 and llvm-strip
regenerates its hashes. The Intel slice remains unsigned, including inside
the universal file. Matching optional symbols are retained as a dSYM with the same
UUID. This is not Developer ID signing, notarization, or runtime qualification:
the initial targets are explicitly experimental until actual macOS tests
pass. No separately installed third-party shared libraries are introduced.
Application link-time optimization uses the pinned LLVM toolchain. Its merged
object stays in the isolated build directory until dSYM generation, preserving
optimized application debug information; it is not a runtime file or a new
host-build default.

The macOS recipe also accepts an internal `deployment` argument for legacy
builds. Targets before 10.8 select the pinned cctools-port classic linker;
it retains the old Mach-O startup and relocation formats. Its Linux-only host
dependencies include TAPI and libdispatch. These tools are build dependencies,
not libraries loaded by the agent. The i386 recipe uses Apple's complete
10.12 SDK, downloaded from two official URLs with a pinned SHA-256.
Full x86-64 and i386 agents cross-link at deployment 10.5 with static
application dependencies, embedded roots, LTO and matching dSYMs. The classic
linker loads the pinned LLVM LTO library explicitly; its companion strip tool
preserves the old loader format. Required integer-division builtins from
LLVM compiler-rt 21.1.7 are linked statically. Preserve their Apache-2.0 with
LLVM-exception notices and corresponding source with redistributed binaries.
Production targets still use macOS 11; legacy Darwin execution remains
unverified.

Legacy source builds use optional native at-family calls where available.
Otherwise, held-directory identity checks and `F_GETPATH` resolve an older
pathname operation inside the platform layer. External directory renames can
race that resolution, and removed directories may be inaccessible. Descriptor
close-on-exec setup is non-atomic on older systems. Read-only tools retain
no-follow/type checks and internal file operations. Legacy monotonic time uses
Mach absolute time, which excludes system sleep; realtime uses gettimeofday.
Pre-10.7 terminal ownership uses a pthread key with real per-thread isolation.

`make -jN prod-macos-universal` uses independent slice prerequisites and
`llvm-lipo` to combine the executables and their dSYM DWARF payloads. The
per-slice code signatures remain intact: thinning the combined executable
must reproduce each original payload byte-for-byte. The combined dSYM must
retain both original UUIDs. This coalescing is packaging, not proof of runtime
compatibility, signing identity or notarization.

## iOS development builds

The [iPhone and iPad app](ios/README.md) uses UIKit, Foundation and the Apple
iOS SDK. `ios/build.sh` checks the XcodeGen 2.49.1 archive before generating a
local project. `ios/deps.sh` verifies source digests and builds static Jansson,
LibYAML, zstd, patched libvterm, Mbed TLS and patched curl with CMake. The
app uses SDK zlib and the bundled curl CA extract. The bundle contains license
notices and its source revision. The device and Simulator archives target
ARM64 and use separate build directories. XCTest and the Python standard
library drive the local fixture. No Apple account is needed for the simulator.

## Android ARM64 development builds

`make android-arm64` cross-compiles for Bionic with NDK 27.0.12077973 on
x86-64 Linux. The build targets API 28 and aligns ELF segments for 16 KiB
pages. It uses Android's resolver through curl's threaded backend, the embedded
CA bundle, libvterm, FFmpeg, Poppler, miniaudio with AAudio, and the shared
RTC and echo cancellation libraries. AAudio remains linked for the lifetime
of the process: Binder callbacks can outlive the last closed device. Office
uses the command interface and requires a separately available engine.

The [app build](android/README.md) uses JDK tools, zip, Android platform 36
and Build Tools 36.0.0. The activity and service use the Android framework.
The APK contains the CLI binary as an extracted native executable. SDK and
NDK licenses require the builder's consent. Local test signing and installation
are separate from the production matrix and updater.

## Parallel production matrix

`make -jN prod-matrix` explicitly builds Linux x86-64/AArch64/i686 and legacy i686, macOS
ARM64/Intel/universal, Windows x86-64/ARM64, FreeBSD amd64/current and legacy,
and OpenBSD 7.9/5.9 amd64. This is the full implemented
set, not the completed legacy/exotic portability roadmap. The remaining ports
are still in development. SDK availability never silently
reduces the requested set; a failed target fails the command.

Each target uses its own `build/matrix/OS-ARCH` Nix output link. Universal macOS
depends on both slices; Nix safely shares immutable dependencies and downloads.
Each running recipe allows one Nix build job and one core, so outer `-jN`
controls concurrent work without multiplying it by another per-target `N`.
Use `make -k -jN prod-matrix` to finish independent targets after a failure;
successful outputs remain available and reruns reuse the Nix store. Ordinary
`make` stays host-only, and `make help` starts no builds or network requests.
The matrix rejects `DEBUG=1`, does not replace the native executable, install
anything, boot QEMU, or contact a model. Build success is not runtime support;
the platform sections retain the actual qualification limits.

## Experimental native Windows x86-64 and ARM64

The x86-64 recipe and internal i686 port link WinPTY 0.4.3 (MIT) console
collection into the same executable. Its first-party C interface
retains the agent's authenticated pipe handles, suspended/job-owned spawning
and explicit parent-death cleanup. The collector has its own hidden console;
no WinPTY DLL, launcher or auxiliary executable is installed. LLVM 21.1.7
libc++/libc++abi use static winpthreads, and the patched static libunwind uses
pthread locks plus VirtualQuery image lookup. These LLVM components retain
Apache-2.0 WITH LLVM-exception, including the GPLv2 compatibility provision.
Preserve the pinned upstream sources, patches and license notices with binary
distributions. The internal i686 port remains outside `PROD_TARGETS` pending
complete runtime qualification.

The common portability header supplies the Windows `ESTALE` fallback for both
UI and filesystem operations, using `EAGAIN` for stale state. Platforms with a
native `ESTALE` value retain it. Queued asset preparation uses the shared UI
cancellation checkpoint on Windows and POSIX.

`nix/windows-legacy.nix` selects LLVM/msvcrt and the shared `nix/windows.nix`
recipe builds static x86-64 Windows Jansson, Mbed TLS, compression,
c-ares, HTTP/2 and GNU Unicode/IDN libraries using the same pinned nixpkgs
sources. It takes the `pkgs` exported by `nix/portable.nix`. The compile API and
PE subsystem baseline is NT 5.2 (XP x64/Server 2003); actual execution is in
Windows PE 10.0.26100.6584 from Microsoft's 25H2 evaluation media. The old-OS
runtime remains unverified. One x64 artifact selects modern native APIs where
available and uses the legacy adapters otherwise. `make prod-windows-x86_64` packages the
complete native executable with static application libraries and embedded roots
at `build/matrix/windows-x86_64/bin/snajpagent.exe`; `.debug/` contains optional
matching symbols. Nix and third-party runtime DLLs are not needed on Windows.
Filesystem/ACL, native Unicode console, process jobs/overlapped pipes, ConPTY,
IRC and provider integration are implemented. Runtime qualification is scoped
to the actual tested modern guests; the Windows cross build is measured with
Office disabled (`WITH_OFFICE=0`), and other architectures remain in progress.

Both Windows targets build IPMItool's LAN and LAN+ transports with WinSock.
Python adapts the extracted sources at build time. The SSH, VNC and SPICE
clients share the existing Mbed TLS libraries. See the [Windows client
checks](QUALIFICATION.md#windows-machine-clients-in-development) for the
development build's runtime coverage.

`make prod-windows-arm64` uses the same recipes with pinned nixpkgs
`ucrtAarch64`, LLVM 21.1.7 and statically linked winpthreads. Its native PE32+
executable is at `build/matrix/windows-arm64/bin/snajpagent.exe`; optional
symbols use the same adjacent `.debug/` layout. The OS UCRT is already part of
Windows ARM64, not an extra application DLL to install. Its UCRT recipe is
independent of the x64 msvcrt baseline. LLVM resource tools receive explicit Windows headers;
autotools and Gnulib probes use their actual pthread link flags.

The ARM64 production build has run in official Windows PE 10.0.28000.1 under
QEMU TCG, with native base/console/file/process checks and real provider
round trips for internal RO, parallel commands and ConPTY. TLS rejects an
untrusted CA and wrong hostname, accepts an explicitly trusted test CA, and
transient HTTP retry preserves the request. Interactive session replay and
normal exit also pass. The executable is
approximately 4.2 MB. This is not full desktop or earliest Windows 10 ARM64
qualification. VM NIC drivers belong to the guest hardware setup, not the
agent's executable dependencies.

The x64 guest also ran existing base/SSE/JSON/wire/Responses/retry tests and
upstream Mbed TLS self-tests without third-party runtime DLLs. An upstream curl CLI
was built only to check the static dependency closure and reported HTTP/2,
IDN, asynchronous DNS, TLS and gzip/Brotli/Zstd. It is not a shipped helper,
an external `/ro` tool. The production agent separately completed native `/ro`,
parallel command and ConPTY provider round trips through a host-local fake
endpoint, plus TLS untrusted-CA rejection, explicit-CA success and hostname
rejection. No paid model was needed for those checks.

`src/platform.c` owns the native clock/entropy/descriptor primitives and
Unicode scalar width. Existing POSIX builds retain libc width behavior;
Windows uses the already statically linked libunistring so supplementary
characters are not truncated to 16-bit `wchar_t`. Keep the upstream license
notices and corresponding source, including winpthreads' MIT/BSD notices
and LLVM's Apache-2.0 WITH LLVM-exception terms. Older Windows still needs
runtime qualification; a DLL import archive renamed to `.a` is never
a self-contained static dependency.

The Windows, early-FreeBSD and OpenBSD `regex` library attribute imports Gnulib's POSIX ERE module
at pinned revision `58df1afe785d3067cfa474ab57ccf283665dfa38` through
`nix/windows-regex.nix`. Only its LGPLv2-compatible module closure is compiled;
no third-party implementation is vendored and no external grep executable is
used. The small first-party charset adapter is GPL-2.0-only. Preserve both
sets of notices and the corresponding source/build recipe when redistributing.

The static engine handles UTF-8 internally, independently of msvcrt's locale
support: its charset, multibyte width, DFA fast path and Unicode character
classes consistently use UTF-8/Unicode. It does not change the process-global
CRT locale or require UCRT or a separately installed regex DLL. The FreeBSD
5.1-based and OpenBSD targets use the same UTF-8 engine with Gnulib multibyte-state and
encoding replacements. Other POSIX builds continue using libc regex.

`src/snag_jansson.h` is the only Jansson include surface in first-party C code. It
prefers a system `<jansson.h>` when one is available. Some minimal qualification
roots carry `libjansson.so.4` without the development header; for those roots the
wrapper falls back to `src/snag_jansson_abi.h`, a GPL-2.0-only first-party ABI
declaration shim. That shim contains declarations only, no parser, encoder,
allocator, object implementation, or upstream Jansson source, and it does not use
the name `src/jansson.h` so it cannot silently shadow a system development
header.

`src/http.h` is the shared libcurl include boundary. Provider transport, bounded
login/token exchanges in `src/auth_http.c`, and the optional binary-update worker
own separate curl handles and share process initialization and certificate-root
setup. Other code uses those owners rather than creating an HTTP client.

A system-library release build still must archive the concrete executable dependency closure for each shipped platform:
the selected Jansson library, libcurl library, and libcurl's enabled TLS,
resolver, compression, HTTP, and other runtime backends. `make depclosurecheck`
uses the platform loader tools (`readelf`/`ldd` on Linux, `otool` on macOS).
Dynamic third-party profiles require resolved libcurl and Jansson linkage. A static
ELF executable has no runtime libraries; a Mach-O executable with statically linked
third-party dependencies retains only Apple system libraries. The checker verifies
those closure shapes, while provider fixtures exercise application capabilities. Set
`SNAJPAGENT_DEP_CLOSURE_JSON=path` or pass `--json-out path` to retain the
JSON record for release evidence. `make evidencebundle` packages that record
with the source-audit and terminal-evidence records for the current host, while
`make releaseevidence` additionally requires live provider access. Once external
platform bundles have been copied into the release workspace, `make
evidencematrixcheck RELEASE_EVIDENCE_DIRS="..."` verifies unique platform ids,
consistent versioning, required platform coverage, terminal evidence, and
live-provider evidence across the matrix. The tree includes local transport
evidence and an optional `make livecheck` harness, but neither local fixtures nor a successful cross-build prove live-provider
or target-platform behavior. Follow RELEASE.md: ship all implemented targets
with actual test scope and experimental qualifications. Optional bundle tools
do not replace that matrix or require unperformed runs to be called passing.
