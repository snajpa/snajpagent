<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Build, test and document snajpagent

[Using the program](DOCUMENTATION.md) · [Design map](design/README.md) ·
[Build profiles](#choose-a-build) · [Tests](#choose-a-test) ·
[Documentation preview](#preview-the-documentation) · [Shipment](#deliver-a-change)

## Choose a build

Use a separate Git worktree for each task. Keep the release tags when cloning:
the build derives its version from Git. Run these commands at the checkout root.

| Goal | Start here |
| --- | --- |
| Work on the terminal, providers or storage | Use the host build below. |
| Reproduce the pinned development environment | [Nix shell on Linux or macOS](nix/README.md) |
| Check a feature or library version | [Dependency inventory](DEPENDENCIES.md) and the summary from `./configure` |
| Build a mobile client | [Android app or CLI](android/README.md#build-from-source) · [iPhone or iPad](ios/README.md#build-and-install) |
| Work on local speech | [Library and checks](native/speech/README.md) · [voice evaluation](tools/voice-evaluation.md) |
| Build standalone targets | `make help`, then [production matrix](RELEASE.md#required-matrix) |

For a host build, use a C11 compiler, pthreads, GNU make (`gmake` on BSD),
pkg-config and the [required libraries](DEPENDENCIES.md). In a fresh checkout:

```sh
./configure
make -j2
./snajpagent -V
./snajpagent -h
```

Compare the printed version with the checkout and inspect `config.mk` for enabled
features. `./configure --minimal` keeps the classic terminal and omits the Vim
workspace, browser terminal, FFmpeg, PDF, local audio and Office dependencies.
Use `--without-av` to omit FFmpeg while probing other features. `make DEBUG=1`
builds with debugging information. Run from the checkout while testing. To
install for your account, use `make PREFIX="$HOME/.local" install` and check
`command -v snajpagent`. The default prefix is `/usr/local`.

## Choose a test

Start with a failing case. For a bug fix, add a permanent regression that
fails before the change and passes afterwards. The [project instructions](AGENTS.md)
cover source style, test scope and integration. Run `make check` for the local
suite. It builds test executables and uses local fixtures including a fake
provider. Keep live accounts, devices and external rooms out of these tests.

| Change | Focused check or fixture |
| --- | --- |
| CLI syntax, usage, onboarding | `tests/test_cli.sh` with the fixture executable; see `make check` for the required environment. |
| Session reports and paging | `python3 tests/test_command_pager.py` after building `tests/snajpagent-fixture`. |
| Workspace focus, editing and quit | With Vim enabled, `python3 tests/test_vm_frontend.py ./snajpagent`. Also try the equivalent standalone action. |
| Terminal redraw, completion or keyboard input | `make tmuxcheck` with tmux installed. |
| Bundled commands | In the Nix development shell, run `python3 tests/test_toolbox.py ./snajpagent`. See [target checks](design/toolbox.md#checks). |
| Tool side effects and policy | `make toolscheck` checks the real binary. `make rulescheck` exercises rule decisions. |
| Journal and history | `tests/test_store` and `python3 tests/test_store_history.py ./snajpagent` after building the fixture. |
| Dependencies or target changes | `make depscheck`, `make portabilitycheck`, `make configurecheck`, `make nixcheck`. |
| Documentation | Render the manual and guides below. Run `python3 tests/release.py` for release and installation checks. |

Run `make stylecheck` across the tree. Use `make sanitizercheck` for ASan and
UBSan. `make sizecheck` reports counts. A skipped device or provider scenario
needs separate evidence; see the [qualification ledger](QUALIFICATION.md).

## Find the source of a change

- **Options and controls:** [shell help](src/cli.c), [slash command catalog](src/commands.c),
  [session handling](src/app.c) and [workspace help](src/vm.c). Check standalone,
  attached and browser behavior before describing a key as universal.
- **A running turn:** follow [request preparation](design/context-lifecycle.md#request-preparation),
  [runtime loop](design/architecture.md#runtime-loop) and
  [storage](design/session-storage.md#status-and-purpose). Compare the first
  response, a tool call and a resumed session.
- **Other subsystems:** use the [design map](design/README.md) to find the
  relevant contract and its neighbors. Check [implementation status](IMPLEMENTATION_STATUS.md)
  for current boundaries. See [code style](design/code-style.md) before editing.

## Preview the documentation

With Python 3 and mandoc installed, run the same renderer and link checks as
the Pages workflow. The temporary copy keeps build products outside the checkout.

```sh
site=$(mktemp -d) &&
cp -R www/. "$site/" &&
python3 tools/manual.py > "$site/manual.html" &&
python3 tests/documentation.py "$site" &&
printf 'Open %s/index.html\n' "$site"
```

Open the printed file in a browser. Select **Guides**, follow the first exercise,
then find `/queue` in **Commands**. Use only Tab and Enter to expand a chapter
and follow its overview. Check a narrow window, a long example and a return link.
Check the terminal edition with `groff -Kutf8 -Tutf8 -man snajpagent.1 | less -R`
and `mandoc -Tlint -Wwarning snajpagent.1`.

| Reader needs | Edit |
| --- | --- |
| Decide what to run | [README](README.md), [home](www/index.html), [downloads](www/downloads.html) |
| Practice and recover | [Local guide](DOCUMENTATION.md), [task guides](www/guides.html), [examples](examples/README.md) |
| Look up exact behavior | [snajpagent.1](snajpagent.1), the source for both terminal and web manuals |
| Navigate the HTML reference | [Renderer](tools/manual.py), [styles](www/style.css) and [checks](tests/documentation.py) |
| Understand an invariant or an exception | [Design](design/README.md), [status](IMPLEMENTATION_STATUS.md), [qualification](QUALIFICATION.md) |

Follow [editorial policy](EDITORIAL.md). Update changed behavior, examples,
troubleshooting and [Unreleased](CHANGELOG.md#unreleased) together. Preserve
published fragments when moving sections. Keep generated `manual.html` out of Git.

## Deliver a change

Record the exact checks, skips and remaining limits. Rebase authorized work
onto current `staging`, compile the combined tree and follow the
[integration rules](AGENTS.md). `master` advances by fast-forward after the
fixture gate. The [release procedure](RELEASE.md) separates branch integration,
development builds, website publication and versioned releases. A source push
leaves the website and existing downloads unchanged.
