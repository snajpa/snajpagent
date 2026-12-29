<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Terminal Markdown Rendering

This note defines the presentation-only Markdown renderer for model text. It
extends the existing streamed terminal renderer and IRC transcript renderer;
it does not add another output subsystem.

For text that moves as you type, check [composer redraws](interactive-io.md#streamed-output-and-typing).
For the same text in another pane, check the [session view](session-view.md).

## Controls And Defaults

Markdown rendering is enabled by default. `[ui] markdown = true|false`
configures it, while `--markdown` and `--no-markdown` explicitly override the
configured value. Supplying either command-line form more than once, or
combining the two forms, is an error just like conflicting color options.

The setting affects model text painted on a terminal. Redirected output,
provider traffic, durable events, partial-response recovery, compaction input,
and IRC frames retain the model's exact UTF-8 bytes. Disabling Markdown restores
the existing terminal-safe, width-wrapped literal presentation.

## Provider Citation Blocks

Some providers annotate web-search references with a private-use block that
opens with U+E200, separates entries with U+E202 and closes with U+E201. The
renderer holds such a block until its terminator arrives, then paints one
compact reference: the distinct integer turns, ascending, with consecutive
turns coalesced into ranges (`[cite: turn 0-2]`, `[cite: turn 1, 4]`). The
per-turn page index is dropped and a repeated turn appears once.

A block that is unknown, malformed, longer than 1024 bytes, or still
unterminated when its item ends is painted unchanged, so provider bytes are
never silently dropped. The rewrite is presentation only and applies
independently of Markdown: redirected one-shot output, provider traffic,
durable events, partial-response recovery and compaction input keep the exact
bytes. Buffering is bounded, so a malformed unterminated block cannot grow
renderer memory.

## Presentation

The renderer recognizes the compact Markdown vocabulary routinely produced by
coding models:

- ATX headings;
- unordered and ordered list markers and block quotes;
- backtick or tilde fenced code blocks with hidden language labels;
- conventional leading-pipe tables with a header delimiter row;
- inline code, emphasis, strong emphasis, and strikethrough; and
- escapes and inline link destinations, which remain visibly attributable.

Each top-level prose paragraph begins with `• ` and has one empty terminal row
above and below, including while incomplete. Adjacent paragraphs share one row;
headings, lists, quotations, fences, tables and prompts respect the same boundary.
The renderer counts existing terminal newlines and adds only the missing ones.
Repeated source blank lines at prose boundaries cannot multiply the gap; internal
code whitespace is preserved. All terminals wrap model prose explicitly at
whole-word boundaries. Both provider-supplied non-blank line breaks and
renderer-generated continuation lines begin with two spaces below the paragraph
text. The renderer buffers an unfinished fitting word across provider/style
chunks until whitespace or item completion, and keeps its punctuation attached.
Overlong words hard-wrap through bounded output. Apostrophes are not special
break markers. When a wrap would otherwise print a separator space as the first
character on the new row, that one space is omitted. Explicit non-blank source
line breaks within one paragraph remain unbulleted. Headings,
list items and block quotes keep their own structural markers. Fenced code
displays its literal contents with optional color and no added characters:
delimiters, language labels, frames and line prefixes stay hidden. Indentation
and internal blank lines remain copyable as displayed. Code gains no paragraph
bullet. The parser discards language-label bytes while streaming.
Standalone terminal output uses soft wrapping for long code lines; prose word
wrapping cannot insert newlines or discard separator spaces from their contents.

Prompt and lifecycle boundaries use the same physical newline count. Consecutive
prompts need no gap; all prompts after other content do. Compaction and every
goal-state notice form one bullet class with a shared gap around the group,
including when deferred rollout notices are replayed. Status queries, no-op
warnings and errors remain ordinary content, not lifecycle transitions.

IRC chat is the one presentation exception: its timestamp and sender prefix
already delimit each independently framed message, so ordinary prose receives
no synthetic bullet or continuation indent. Genuine Markdown list items retain
their list bullets, and all other Markdown constructs remain enabled.

Conversation-block spacing and prose boundaries share the renderer's physical
newline accounting. The terminal parks below unfinished prose using its existing
unfinished-line cursor detour; the next delta restores the exact output endpoint,
including pending right-margin wrap and combining characters. The composer is
redrawn immediately and erased before output, including when it contains a draft;
no WIP prompt snapshots are left in scrollback. This is temporary
presentation space, not delivered text. No paragraph buffering or transcript
repaint is needed. Completion/abort commits the shared separator. Independently
framed IRC chat retains its existing compact timestamp-and-sender layout. Submitted input and the first model block have one
empty terminal row between them. A completed model block and the following
input prompt also have one empty row, whether the model ends with
prose, a heading, an unordered or ordered list, a block quote, fenced code, or
a pipe table, as well as literal output with Markdown disabled. Existing
trailing newlines count toward the boundary, and repeated prompt preparation
adds nothing after the required two newline transitions are present.

Headings, quotations, lists, code, and inline spans have readable structural
fallbacks when color is disabled. When color is active, they use only ordinary
SGR attributes and the existing broadly supported 16-color palette. Link
destinations remain visible; the renderer does not emit terminal hyperlink
control protocols. Raw HTML and unsupported Markdown stay terminal-safe and
readable rather than being interpreted as terminal control data.

A table is recognized only when consecutive lines begin, after at most three
spaces, with `|`, and its header is followed by a delimiter row with the same
number of cells. Each delimiter cell has at least three hyphens; leading and
trailing colons select left, center, or right alignment. A trailing outer pipe
is optional. Escaped pipes and pipes inside matching backtick spans do not split
cells. Inline Markdown remains active inside cells, and the header is bold when
color is enabled. Tables are bounded to 16 columns; malformed or larger
candidates retain readable literal Markdown.

Grids that fit naturally retain their widths. Wider grids share the available
content width across long columns while retaining shorter columns and whole-word
minima. Cell text wraps at word boundaries; alignment and blank continuation
cells keep columns intact, and horizontal rules separate wrapped logical rows.
A vertical `Header: value` layout remains for terminals too narrow for those
minima, with a left border on every continuation line. Missing body cells remain
empty and surplus cells are ignored.

The existing inline renderer prepares each cell's visible text and semantic
style masks. Measurement, wrapping and output share terminal-safe display widths
and styled output; Markdown is never reparsed after splitting a line. Color is
applied at emission, so a display-mode change cannot leave stale captured colors.
Only the current row is retained in addition to the bounded source table; link
expansion is bounded at twice the public-item limit per buffer. Parsing, measuring
and row output retain UI checkpoints. Streamed, replayed and resized rendering
uses current terminal width; provider, durable and redirected bytes remain exact.

The parser is deliberately bounded and presentation-focused, not an HTML or
CommonMark conformance engine. It recognizes complete, well-formed constructs
greedily and never executes embedded content.

## Streaming And Chat

Parser state lives in the existing public-item render state. Constructs may be
divided at arbitrary provider and UTF-8 delta boundaries. Semantic text from
an unfinished fitting word, incomplete UTF-8 sequence, syntax-only delimiter
or potential table may remain pending. Complete words are painted together;
item completion flushes the final word. Width and byte bounds flush overlong
words independently of provider chunk size. A validated table is buffered through its last consecutive
row because final column widths determine whether grid or narrow rendering is
safe. Candidate text is replayed through the ordinary Markdown path if the
required delimiter row does not validate.
The renderer resets and reapplies active attributes around each terminal write
so composer redraws, status transitions, errors, and later output cannot inherit
model styling. Existing native/fallback wrapping, exact-margin handling, typing pauses, and
stream abort behavior remain in force. Markdown text and literal terminal text
share the same wrapping policy; Markdown does not carry a separate word-break
implementation.

Networked final answers remain local rollout content. Only `irc_send` publishes
model-authored IRC text. When explicit local sends or remote non-operator
messages are painted in the scrolling chat UI, the same Markdown presentation
is applied after the timestamp and sender prefix, without synthesizing a prose
bullet. Operator chat, topics,
membership notices, and protocol diagnostics remain literal. Fenced-code state
may continue across consecutive IRC lines from the same agent; unrelated
senders cannot inherit it. Replayed assistant history in either view uses the
same static model-text presentation. Because IRC messages are independently
framed lines, table recognition does not join separate IRC messages into one
table.

## Acceptance

- Renderer unit tests split every relevant delimiter and multibyte character
  across calls, verify the final styled and no-color presentations, exercise
  abort/reset and terminal safety, and prove delivered bytes remain exact.
- Table tests cover left/center/right alignment, inline styling, escaped pipes,
  optional trailing pipes, byte-at-a-time streaming, malformed fallback, exact
  durable bytes, disabled Markdown, and narrow-terminal labeled rows.
- Configuration tests cover the default, both Boolean values, invalid values,
  and duplicate assignment. CLI tests cover both overrides and conflicts.
- Deterministic tmux coverage checks a genuinely paced Markdown response before
  completion, its byte-exact durable form, static Markdown in the IRC chat UI,
  rollout prose bullets, unbulleted IRC prose, genuine IRC list bullets,
  native soft-wrap copy/resize behavior, fallback two-space rollout
  continuation lines, discarded wrap-separator spaces,
  aligned and narrow tables, exact submitted/model and every-block-type/prompt
  boundaries, the disabled setting, width safety, and absence of raw escape
  leakage.
- Focused renderer and terminal regressions validate the changed behavior.
  Integration follows AGENTS.md's post-rebase build policy; broader sanitizer
  and full-suite results are recorded only when actually run. `make sizecheck`
  reports counts only.
