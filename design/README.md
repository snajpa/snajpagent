<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Design map

[Learn the controls](../DOCUMENTATION.md) · [Build and test](../CONTRIBUTING.md) ·
[Current implementation](../IMPLEMENTATION_STATUS.md) · [Test evidence](../QUALIFICATION.md)

## Follow one request

Start with [architecture](architecture.md). Trace a prompt through the owner,
then repeat the trace after a detach and resume. These boundaries explain why
what the operator sees, what the provider receives and what the journal saves
can differ.

1. **Input:** [interactive I/O](interactive-io.md) decides whether Enter submits,
   steers or sends chat. [Prompt history](interactive-io.md#persistent-prompt-history-and-reverse-search)
   keeps typed drafts separate from the transcript.
2. **Request:** [authentication](authentication.md) identifies the account.
   [Model discovery](model-cache.md) resolves the selector and limits.
   [Context lifecycle](context-lifecycle.md) defines the projection sent to the provider.
3. **Effects:** [tool capabilities](tool-capabilities.md) define available operations.
   [Rules](io-rules.md) decide which calls can run. [Operator-first execution](operator-first-execution.md)
   records the scheduling rationale for steering and ongoing jobs.
4. **Output:** [Markdown rendering](markdown-rendering.md) covers presentation.
   [Session views](session-view.md) carry state to another frontend.
5. **Recovery:** [session storage](session-storage.md) describes the journal,
   checkpoints and readers. [Goals](goals.md) decide which work may continue.
   [Goal denial isolation](goal-denial-isolation.md) covers one denied automatic turn
   while other goals remain eligible.

## Trace a workflow across components

| Symptom or change | Read first | Check next |
| --- | --- | --- |
| A pane controls the wrong agent | [Workspace owners](vim-mode.md#attached-terminal-panes) | [Session view protocol](session-view.md#messages) and [input parity](interactive-io.md#single-session-and-vim-consistency) |
| The browser loses an edit or repaints a row twice | [Browser terminal](vim-mode.md#browser-terminal) | [Streaming and typing](interactive-io.md#streamed-output-and-typing) |
| A reply goes to the wrong room | [IRC chat](irc-chat.md#operator-chat-and-rollout-ui) | [Private routes](session-view.md#private-query-routes) and [IRC recovery](context-lifecycle.md#authoritative-irc-checkpoint-state) |
| A download waits after reconnect | [Remote terminal](remote-terminal.md#transfer-handoff) | [Durable outbox](remote-terminal.md#durable-outbox) and [delivery](tool-capabilities.md#workstation-file-delivery) |
| A voice request arrives late or twice | [Voice request correlation](voice-interface.md#concurrent-request-correlation) | [Voice records](session-storage.md#voice-observations) and [evaluation](../tools/voice-evaluation.md) |
| Guidance persists after leaving a project | [Skills and roles](skills.md#atomic-state-and-lifetime) | [Temporary work](context-lifecycle.md#temporary-project-work) |
| A shell command runs a different utility | [Bundled commands](toolbox.md) | [Shell selection](../examples/README.md#choose-a-command-shell) |
| A remote tool is missing | [MCP discovery](mcp.md#catalog-and-turn-boundaries) | [Policy](io-rules.md#3-semantics-and-limits) and [configuration examples](../examples/README.md#mcp-servers) |
| A model changes on resume | [Selector grammar](model-cache.md#typed-selector-grammar) | [Binding changes](context-lifecycle.md#binding-changes-and-opaque-state) and [provider capture](session-storage.md#provider-capture-during-full-replay) |

## Read a design record

Use the [manual](../snajpagent.1) for the interface in this checkout. Design
records also contain earlier decisions, implementation stages and acceptance
criteria. Compare a proposed requirement with the [status by subsystem](../IMPLEMENTATION_STATUS.md)
and its tests before assuming a build implements it.

- [Code style](code-style.md) and [editorial policy](../EDITORIAL.md) govern changes.
- [The October 1, 2026 audit](regression-audit-20261001.md) covers a fixed set of commits.
  The [changelog](../CHANGELOG.md) tracks later changes by version.
- [Dependencies](../DEPENDENCIES.md) records linked libraries, patches and target
  constraints. [Release policy](../RELEASE.md) defines what ships and when.
