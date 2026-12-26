/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_SESSION_HOST_H
#define SNAJPAGENT_SESSION_HOST_H

#include "base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A transport slice, not a limit on session input, output or retained history. */
#define SNAG_SESSION_FRAME_MAX 16384u
#define SNAG_SESSION_HEADER 8u
#define SNAG_SESSION_ENDPOINT "terminal.sock"
#define SNAG_SESSION_VIEW_ENDPOINT "view.sock"
#define SNAG_SESSION_BUSY "session already has a terminal or attachment reservation"
/* RESERVE is empty unless a local resume confirmation requests replacement.
 * Older owners reject the one-byte request without releasing their terminal. */
#define SNAG_SESSION_REPLACE 1u
#define SNAG_SESSION_COMMIT_BYTES (4u + 4u * SNAG_TERMINAL_NAME_BYTES)
/* Transfer/source UUIDs, two offset/sequence/SHA-256 cursors, source sequence,
 * record count, and requested mode. Integers use explicit little-endian bytes. */
#define SNAG_SESSION_VOICE_BYTES (16u + 16u + 48u + 48u + 8u + 8u + 1u)
#define SNAG_SESSION_VOICE_MODE (SNAG_SESSION_VOICE_BYTES - 1u)
enum snag_session_voice_mode {
    SNAG_SESSION_VOICE_OFF, SNAG_SESSION_VOICE_ON, SNAG_SESSION_VOICE_MUTED
};

/* OUTPUT_ACK carries a two-byte little-endian cumulative write offset within
 * the current OUTPUT frame. QUITTING announces a hard escape, completed by EOF.
 * BOUND follows destination READY and old-source drain, before new input. */
enum snag_session_message {
    SNAG_SESSION_RESERVE = 1, SNAG_SESSION_READY, SNAG_SESSION_COMMIT,
    SNAG_SESSION_INPUT, SNAG_SESSION_OUTPUT, SNAG_SESSION_RESIZE,
    SNAG_SESSION_DETACH, SNAG_SESSION_EXIT, SNAG_SESSION_SWITCH,
    SNAG_SESSION_ERROR, SNAG_SESSION_SUSPEND, SNAG_SESSION_QUITTING, SNAG_SESSION_OUTPUT_ACK,
    SNAG_SESSION_BOUND, SNAG_SESSION_OFFER, SNAG_SESSION_PROGRESS,
    SNAG_SESSION_RELEASE, SNAG_SESSION_RELEASED, SNAG_SESSION_STATUS, SNAG_SESSION_COMMAND
};

/* Capability-gated command reference: owner instance + request ID (hex bytes).
 * Its acknowledgement echoes that reference followed by one admission byte. */
#define SNAG_SESSION_COMMAND_BYTES (2u * SNAG_ID_HEX_LEN)

struct snag_session_packet {
    unsigned char bytes[SNAG_SESSION_HEADER + SNAG_SESSION_FRAME_MAX];
    size_t used, offset;
};

struct snag_session_listener {
    int fd, dir_fd;
    uint64_t device, inode;
    bool view;
};

struct snag_session_process {
    int master, slave, peer;
    uint64_t child;
    struct snag_terminal_profile profile;
};

bool snag_session_host_supported(void);
/* Call before creating any threads, with all three standard descriptors on
 * the same terminal. Returns 1 in the replaceable frontend (peer and child
 * set), 0 in its surviving owner (private master/slave/peer set), or -1 before
 * forking on failure. The owner has a separate session/controlling terminal;
 * frontend EOF never closes its private PTY. Setup failure in the child exits
 * with status 125. This does not acquire a session lock or publish an endpoint. */
int snag_session_process_start(struct snag_session_process *);
/* Close owned descriptors only; never signal the child or any process group. */
void snag_session_process_close(struct snag_session_process *);
/* Exec a fresh single-threaded bootstrap before it forks the native owner.
 * The returned private stream sends one READY session ID or ERROR diagnostic.
 * NULL terminal selects a fresh cooked PTY; cwd is an optional new-session file root.
 * Closing it never cancels startup. Reap only the short-lived bootstrap. */
struct snag_term_host;
int snag_session_launch(const char *program, const struct snag_term_host *terminal,
    const char *dotdir, const char *id, const char *name, const char *cwd,
    const char *endpoint, const char *nick, uint64_t *child);
void snag_session_launch_reap(uint64_t *child);
/* Redraw an external foreground job on this owner's private controlling PTY. */
int snag_session_process_redraw(const struct snag_session_process *);
/* Caller holds the session's writer lock throughout listener lifetime. Never
 * duplicate/open/close that lock here: POSIX record locks belong to a process. */
int snag_session_listener_open(struct snag_session_listener *, int dir_fd,
                               const char *dir_path, int lock_fd);
int snag_session_view_listen(struct snag_session_listener *, int dir_fd,
                              const char *dir_path, int lock_fd);
int snag_session_view_connect(int dir_fd, const char *dir_path);
/* Independently versioned SV/1 frames; terminal commands are capability-gated SA/5. */
int snag_session_view_packet_read(int fd, struct snag_session_packet *);
int snag_session_view_packet_set(struct snag_session_packet *, const void *, size_t);
void snag_session_listener_close(struct snag_session_listener *);
/* Checked private endpoints return nonblocking, close-on-exec streams. On
 * message-credential hosts, callers must finish peer_verify before admitting
 * the first frame. Connecting or probing never reserves an attachment. */
int snag_session_listener_accept(const struct snag_session_listener *);
int snag_session_endpoint_connect(int dir_fd, const char *dir_path);
/* Read-only status: 1 attached, 0 detached, -1 unavailable. Never reserves a
 * terminal. STATUS has an empty request and a one-byte boolean response. */
int snag_session_endpoint_status(int dir_fd, const char *dir_path);
int snag_session_stream_pair(int fds[2]);
#ifndef _WIN32
int snag_session_inherited_channel(const char *descriptor);
#endif
/* 1 same effective user, 0 awaiting first kernel credential, -1 refusal/error.
 * Does not consume frame bytes. Cache success only for this connection. */
int snag_session_peer_verify(int fd);
/* A complete frame returns 1; partial/would-block returns 0; errors return -1.
 * Reset a received packet only after its payload has been consumed. */
int snag_session_packet_read(int fd, struct snag_session_packet *);
bool snag_session_ready_id(const struct snag_session_packet *, char id[SNAG_ID_HEX_LEN + 1u]);
int snag_session_packet_write(int fd, struct snag_session_packet *);
int snag_session_packet_set(struct snag_session_packet *, enum snag_session_message,
                             const void *, size_t);
int snag_session_commit_set(struct snag_session_packet *, const unsigned char geometry[4],
                             const struct snag_terminal_profile *);
enum snag_session_message snag_session_packet_type(const struct snag_session_packet *);
size_t snag_session_packet_length(const struct snag_session_packet *);

#endif
