/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_TLS_H
#define SNAJPAGENT_TLS_H

#include "net.h"
#include <stdbool.h>

struct snag_config;
struct snag_tls_config;
struct snag_tls;

/* The listener or client owns one immutable configuration for all its sockets. */
struct snag_tls_config *snag_tls_config(const struct snag_config *, bool server);
void snag_tls_config_free(struct snag_tls_config *);
struct snag_tls *snag_tls_open(struct snag_tls_config *, snag_socket, const char *hostname);
void snag_tls_close(struct snag_tls *);
/* Translate application readiness to socket readiness and back. The caller
 * keeps the descriptor and ordinary read/write buffers throughout a retry. */
short snag_tls_poll(struct snag_tls *, short events, int *timeout_ms);
short snag_tls_step(struct snag_tls *, short revents);
ssize_t snag_tls_read(struct snag_tls *, void *, size_t);
ssize_t snag_tls_write(struct snag_tls *, const void *, size_t);
bool snag_tls_writing(const struct snag_tls *);

#endif
