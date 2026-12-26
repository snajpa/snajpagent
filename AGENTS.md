<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Project Instructions

KISS is the first engineering rule for this repository. Use the smallest design
that correctly solves the current problem. A larger design needs a concrete
reason from the code in front of you, not a guess about future needs.

Every new limit or abstraction needs a concrete resource or correctness reason.
Proposed defensive caps are not requirements. Preserve actual safety contracts
without inventing session-wide quotas or adding accounting policy for convenience.

Shipment policy: once relevant tests have passed at least once, rebase onto
current master and compile the combined tree. A successful post-rebase build
is sufficient, including after conflict resolution, to integrate and push
authorized work to master; do not require
another full test run, fresh sanitizer run, or expanded validation campaign.
Preserve the existing passing evidence and report its actual scope honestly.
Fix known product failures and build failures; do not conceal them behind an
earlier pass. Publication still requires the operator's shipment authority.

Project shorthand: when the operator says **ship**, push the source to `origin`
through `staging` and `master`, build the three macOS targets (Intel, Apple
Silicon and universal), and build the native `snajpadev` executable. This is
source and development-binary delivery, not a version bump, release tag,
website deployment or full production-matrix release unless separately stated.

## One worktree per worker

Every agent or concurrent worker uses its own `git worktree` for snajpagent.
Do not edit, build, commit or install from another worker's worktree, and do not
treat the canonical `/root/snajpagent` checkout as a shared workspace. Create
one worktree per task (for example
`git worktree add -b <branch> ~/ai/worktrees/<short> <base>`), keep it clean at
handoff, and re-check the target branch tip and the installed binary version
immediately before landing or installing. Shared checkouts caused avoidable
divergence: master moved under an in-flight task and an installed binary was
briefly downgraded.

## Autonomous delivery and design ownership

Lead assigns complete outcomes; assigned agents deliver them through authorized
shipment. Own process and resource-accounting repairs as part of the outcome.
Routine design, review, validation and bookkeeping never require a return trip to
Lead, an ACK or another GO. Resolve stale aggregates from their actual components;
propagate evidenced retirements through derived comparisons and retain real peer
demand, positive uncertainty and safety floors. Use one-way material results when
coordination helps, without request/reply status loops. Hold only a genuinely
unavailable dependency and continue other ready work.

Agents own ordinary engineering decisions, including tool designs, schemas and
implementation approach. A written design is a normal deliverable and is
followed by implementation, tests and landing in the same autonomous flow; it
is not an approval gate and does not need operator review first. Operator
decisions are limited to version changes, publication beyond the recorded
authority, hardware actions and genuine scope or policy changes. Solve genuine
engineering blockers (for example an integration that would downgrade a shipped
artifact) rather than deferring them.

## Staging

Integration happens on the `staging` branch, which tracks `master`. Authorized
work lands there first: rebase it onto current `staging`, compile the combined
tree, and run the fixture-based suite (`make check`, which drives the local fake
provider; live-provider checks are not part of the gate). A green `staging`
tree advances `master` by fast-forward, and release tags are cut from `master`
only after that. Version changes and publication remain with the operator.

The gate exists because `master` is the release line: tags, production-matrix
binaries and the updater channel all descend from its commits, so unvalidated
work must not reach it. A change that cannot pass the suite stays on its own
branch rather than blocking `master`. Two distinct things are called staging —
this integration branch, and the release staging directory that
`tools/release.py stage` writes; `RELEASE.md` covers the second.

Source and test line counts have no limits or per-file review thresholds.
`make sizecheck` reports counts only. Keep designs simple through ordinary
code review; reintroducing numeric limits requires an explicit operator request.

When presenting options, make the simplest viable design the default
recommendation. Only offer a larger variant as an exception, and spell out the
current concrete reason it is needed.

Do not add a second knob, mode, abstraction, helper binary, or subsystem when
one clear behavior is enough.

When a provider lacks an optional native endpoint, keep the user-facing behavior
working through the existing provider path whenever practical.

## Version authority

The operator alone decides when versions change and approves the version.
“Ship it” authorizes only the requested scope, not a version bump or a new stable
release. The complete-matrix policy applies after that decision. Keep the
approved base for authorized Git-suffixed development builds; fixture versions,
agent plans and push tokens never authorize a new base or stable promotion.
Ask before a version-changing step when the operator's decision is absent.
The canonical release workflow creates the approved Git tag first, then lets
the build system derive its version. Manual overrides remain available but are
not required for an ordinary release. See `RELEASE.md` for the release boundary.

## Shared IRC server

Parallel workers share one IRC server instead of each hosting their own. Exactly
one worker hosts at a time and publishes the endpoint in
`~/ai/state/snajpagent/shared-irc.json`; everyone else reads that file and
connects (`-c localhost:6667`, or `[irc] client = localhost:6667`). Never start
a second server while a published endpoint is healthy. A missing, expired or
dead-pid entry means nobody hosts: run `~/ai/bin/snajpagent-shared-irc`, which
starts one under a PTY, waits for the port and publishes the entry, or just
refreshes it when a server is already listening. `snajpagent-shared-irc.timer`
runs that script every two minutes, so a host exists without anyone asking and
a second agent cannot start a competing one.

`make check` and the tmux/PTY suites keep their own fixtures and must not depend
on the shared server. See
`~/ai/docs/projects/snajpagent/reference/shared-irc-server.md`.

## Single-session and Vim consistency

Keep shared workflows consistent in a standalone session and a Vim session
pane. Use one implementation wherever possible. Document and test necessary
mode-specific differences. See the [interactive contract](design/interactive-io.md#single-session-and-vim-consistency).

## Regression tests

Every bug fix must include a permanent regression test in the same change.
Reproduce the reported failure before the fix and verify the corrected behavior
afterwards; record any case that cannot be reproduced. Cover relevant interactions
and failure paths, not only the successful example. Temporary probes and manual
checks support diagnosis but do not replace committed regression coverage.

Prefer Python tests using the existing CLI, PTY/tmux and local fake-provider
support. Add the coverage needed for correctness. Keep tests clear and focused,
with bounded runtime and resources.
Use C tests when an internal invariant cannot be exercised adequately through
Python. Use the existing test framework.

## User documentation

Every feature and user-visible behavior change includes its documentation in the
same change. Review the complete affected workflow: manual reference, tutorial,
troubleshooting, README/website, design/status, examples and Unreleased changelog.
Documentation is part of implementation and shipment, not deferred cleanup.
The durable local policy is
`~/ai/docs/projects/snajpagent/reference/documentation-maintenance.md`; it adds no
new harness or release-version authority. When that AI workspace is unavailable,
the requirements in this file and EDITORIAL.md still apply.

Follow [EDITORIAL.md](EDITORIAL.md) for project prose. It prohibits negation-led
reframing, personal narratives, source-detail overfitting and defensive filler.
Select information for the reader's action on that surface; preserve necessary
technical conditions and safety limits. Apply corrections to surrounding copy.

Website publication is manual-only. Source pushes do not deploy Pages.
Deploy an authorized release only with its complete downloads; follow RELEASE.md.
Keep pages.yml manual-only rather than restoring deployment on every push.

Every new version must ship binaries for the entire implemented production
matrix and update the website downloads in the same release. Follow
`RELEASE.md`; `PROD_TARGETS` is the current required matrix. New implemented
targets join automatically; experimental status is disclosed, not an excuse
to omit an artifact. Local builds and source pushes are not binary releases.

`snajpagent.1` is the complete user-manual source. Changes to user-visible
options, commands, defaults, tools, limits, lifecycle, networking or security
must update the relevant manual sections in the same change. Check claims
against source and focused tests, not older prose. Keep README and `www/index.html`
in sync when introductory workflows change; teach rollout before native
networking. Their prose budgets are 2,700 and 1,200 words respectively, excluding
code, not targets. They are unrelated to runtime context limits.

Render the affected manual text with `groff -Kutf8 -Tutf8 -man snajpagent.1` and check
its examples and links before shipping documentation changes. The existing Pages
workflow formats that same file with mandoc as `manual.html`; do not hand-edit
or check in a second generated manual. Keep the source outline task-oriented,
preserve the full reference, and derive web contents from its headings. Check
reading hierarchy, code/definition layout and keyboard navigation, not only
page overflow. Screenshots must be real program captures with
correct status fields and current rendering, never synthesized or recolored.

## Code style

All code follows [design/code-style.md](design/code-style.md). `make stylecheck`
enforces its mechanical subset across the complete tree, including existing code.
`tools/check_style.sh --changed <base>` narrows the scan to added lines using the
same rules. Keep mechanical reformatting in a separate change from behavior fixes.
