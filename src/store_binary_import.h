/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_STORE_BINARY_IMPORT_H
#define SNAJPAGENT_STORE_BINARY_IMPORT_H

#include "store_binary_replay.h"
#include "store_internal.h"

struct snag_context_control;

struct snag_binary_import_result {
    struct snag_legacy_recovery legacy;
    struct snag_binary_recovery native;
    /* Owning, valid only after whole-stage success. */
    struct snag_binary_checkpoint_sources sources;
    char source_sha256[SNAG_SHA256_HEX_LEN + 1u];
    unsigned char semantic_digest[32];
};

#ifdef SNAJPAGENT_TEST_STORE_FIXTURES
/* Stage a native journal from a stopped, exclusively locked JSONL source.
 * The caller owns an empty, readable/writable, private regular destination and
 * excludes all other access to it. Descriptors remain caller-owned. The source,
 * including its descriptor position, is unchanged; destination position advances.
 * Failure leaves provisional destination bytes for the caller to discard, never
 * a publishable session. Restored must be initialized and state-only; only full
 * success adopts it. Release previous result.sources before reusing result.
 * Result contains diagnostics on failure; sources are owned only on success.
 *
 * Replays the source strictly, batches bounded field-shaped records, replaces
 * derived checkpoints with explicit metadata, then verifies native semantic
 * event digests and core state against legacy replay. Matching current-response
 * snapshots reference complete streams or their first fragments; other snapshots
 * remain literal. Receipt-backed turns reuse matching fields from the current
 * input or queue head, preserving creation/content and latest-edit text ownership.
 * Source identity is rechecked after verification. Reports and retains an
 * incomplete source tail without repair. Adoption cursors are verified in the
 * legacy prefix and replaced by native logical starts; physical cursors are
 * independently reconstructed for comparison. Process-result log boundaries map
 * to native half-open sequence ranges. Original presentation coordinates remain
 * exact for provider/history reconstruction and never become native I/O hints.
 * No other reference construction, provider checkpoint, index, fsync, format selection,
 * old-writer exclusion or publication is provided by this test-linked stage. */
int snag_store_import_binary_journal(struct snag_session *source, int destination,
    struct snag_session *restored, struct snag_binary_import_result *result,
    char *error, size_t error_size);
#endif /* SNAJPAGENT_TEST_STORE_FIXTURES */

/* Stream a stopped locked legacy source into a separate empty native owner and
 * empty derived-index file. Source bytes, descriptor position and state remain
 * unchanged. Target keeps its path/fd owners; only complete success adopts native
 * state/provider custody. Result owns sources only on success. Failure leaves
 * target state unchanged and provisional destination bytes unpublishable.
 * Index scratch covers one batch, not the whole source. Descriptors stay owned
 * by the caller; attach the index and establish checkpoint/directory durability
 * before publication. Optional existing context control cancels record visits
 * and provider reconstruction; cancellation preserves source and target state. */
int snag_store_stage_binary_session(struct snag_session *source, struct snag_session *target,
    int index_fd, struct snag_binary_import_result *result,
    const struct snag_context_control *control, char *error, size_t error_size);

/* Publish a stopped legacy directory in place while its original writer lock
 * remains held. Source must refer to events.jsonl, or to the retained copy at
 * .legacy-source/events.jsonl after an interrupted cutover. Keep all source
 * bytes there and publish journal.bin last; its presence selects native format.
 * Source state/fds remain legacy owners and the caller closes them afterwards.
 * Failures retain identifiable provisional files. A failure after final rename
 * reports uncertain durability and never attempts to roll back native selection.
 * Result owns staged sources on completed construction; release on every outcome. */
int snag_store_convert_binary_directory(struct snag_session *source,
    struct snag_binary_import_result *result, const struct snag_context_control *control,
    char *error, size_t error_size);

/* Repack stopped native records without changing any record bytes or sequence.
 * The separate empty target keeps its descriptors and acquires verified state,
 * provider/provenance and a new index/checkpoint on success. */
int snag_store_stage_optimized_session(struct snag_session *source, struct snag_session *target,
    int index_fd, const struct snag_context_control *, char *error, size_t error_size);

/* Seed a new native writer from a strictly verified in-memory prepared journal.
 * prepared stays unchanged, including its callbacks and pending bytes. target
 * holds a separate empty private journal and its exclusive lock; it has no state
 * or callback owner yet. Only success adopts native state, provider capture and
 * writer provenance into target, retaining its descriptor/path ownership.
 * Failure leaves target ownership unchanged and may leave unpublished journal
 * bytes for the caller to discard. index is an empty output buffer; success
 * returns the derived cache bytes for the independently verified seed frontier.
 * Failure preserves index. No JSONL file or checkpoint is created; the caller
 * establishes index-file and directory durability and publication separately. */
int snag_store_seed_binary_session(struct snag_session *prepared, struct snag_session *target,
    struct snag_buf *index, char *error, size_t error_size);

/* Prepare all four native files in a private sibling, then publish its name under
 * the store's parent-directory namespace lock. Pre-publication failures preserve
 * prepared and retain identifiable provisional bytes for recovery. Publication
 * adopts the native owner; a later parent-sync failure reports uncertainty and
 * leaves that owner installed. Pending bytes must exactly cover the accepted
 * prepared extent. The caller excludes uncoordinated name changes. */
int snag_store_persist_binary_session(struct snag_store *, struct snag_session *,
    char *error, size_t error_size);

#endif
