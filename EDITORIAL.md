<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Editorial policy

Write direct, useful project prose. These rules apply to public pages, README,
manuals, release descriptions and task-facing explanations about this project.

## Prohibited habits

- **Negation-led reframing.** Do not introduce a subject through “it's not X,
  it's Y”, “not just X”, “more than X”, “X rather than Y”, or an equivalent
  invented opposition. State the behavior, purpose or instruction directly.
  Changing the connective while retaining the same comparison does not fix it.
- **Personal framing.** Do not mention the author, operator, acquaintances or
  people from source conversations in explanatory or promotional copy. Exclude
  personal anecdotes, testimonials, quoted chat and self-referential stories.
  Keep required credits and legal attribution in their designated locations.
- **Source-detail overfitting.** Do not turn a supplied message, screenshot,
  objection or isolated example into a required paragraph, slogan, personality,
  workflow or prominent feature. Establish the product behavior and consider
  the whole task before selecting material.
- **Defensive filler.** Do not answer hypothetical objections or narrate internal
  plans, audit precautions, editorial choices or evidence collection on a page
  where they have no bearing on the reader's action. Delete irrelevant material.
  State current capabilities directly. Continuity claims belong only where a
  release comparison or transition affects the reader's decision.
  Avoid repeating a fact as a disclaimer or explaining what an absent feature
  would have meant. Keep test history, validation methods, earlier-build
  comparisons, evidence provenance and qualification TODOs out of homepage,
  download and introductory workflow copy. A sentence pointing to those records
  is still process commentary. Link references for a reader's actual task.
- **Promotional padding.** Omit generic praise, anthropomorphism, superlatives
  and claims of simplicity or usefulness that add no concrete information.

## Choose information for its location

Every paragraph must answer a question relevant to that location:

- Homepage: what the program does, how using it works, where to get it.
- Downloads: available files, which one to choose, requirements, checksums and
  installation. Put debugging resources separately. Keep future ports and
  release-maintenance commentary in source/status or release documentation.
- README: first useful workflows and links to further controls.
- Manual: complete syntax, behavior, defaults, conditions, failures and recovery.
- Qualification and development notes: exact test scope, known gaps and plans.

Preserve concrete facts that affect safety, compatibility, privacy or execution.
State the condition and consequence where the reader needs them. A warning such
as “Anyone who can reach the IRC listener can join” is required information. On introductory
surfaces, give runtime requirements, known compatibility limits and concise status
labels such as “experimental”. Keep test coverage and outstanding checks in
qualification or release records. Do not replace unsupported claims with implied
support when shortening copy.

Negation in a factual restriction, command, code sample or necessary permission
boundary is allowed. Comparisons belong where a reader actually chooses between
alternatives, with the difference stated precisely. Person-like example handles
may identify message recipients; they must serve the command being taught.
Attribution must be accurate and confined to its required purpose.

## Keep documentation current

Each feature or behavior change updates the complete manual and all affected
examples, tutorials, troubleshooting, README/website, design and status text in
the same change. Verify defaults, limits, command timing, failure/recovery and
platform claims against current source and evidence. Add an Unreleased changelog
entry while preserving historical release facts. Current-source documentation
must distinguish features absent from the downloadable stable release.

Render the manual and check affected examples/links before shipment. Use existing
project tools; a source push does not publish the website. AGENTS.md and the local
AI documentation-maintenance policy describe the development obligation.

## Review

Read each surface in order. Ask what the reader gains from each paragraph;
remove irrelevant text and repeated justification. Check rhetorical patterns
and personal mentions in surrounding passages, not only the reported sentence.
Verify technical claims against current source and preserve necessary conditions.
Use ordinary editorial review; do not add a word blacklist, scoring system or
  prose-generation framework. Record findings briefly in working notes.
