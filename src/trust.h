/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SNAJPAGENT_TRUST_H
#define SNAJPAGENT_TRUST_H

#include <stddef.h>

#ifdef SNAJPAGENT_CA_BUNDLE
/* A temporary PEM copy, including the final NUL. Shared compressed image
 * for libcurl and direct TLS sockets. The caller frees the copy. */
unsigned char *snag_trust_bundle(size_t *length);
#endif

#endif
